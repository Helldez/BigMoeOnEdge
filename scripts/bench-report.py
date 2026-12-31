#!/usr/bin/env python3
"""One reproducible benchmark, printed as a block to paste into a benchmark report or an issue
(docs/community-benchmarks.md). Linux, macOS and Windows, any model, Python 3.8+ and nothing else.

  bench-report.py MODEL.gguf [bmoe-cli flags...]   the protocol: bmoe-cli with --auto
  bench-report.py --app [URL] [--api-key KEY]      the model open in the app or a server, as it is set

The first form is the row for the table. It loads the model up to four times with --auto, because the
planner learns between loads (docs/measured-planning.md): the first load, the plan on its record (the
row), that plan with --overlap pinned (only where experts stream), and that plan on a long prompt.
Flags after the model reach bmoe-cli as they are and are named in the report: they measure those
settings, which is what an issue about them needs.

The second form changes no setting and loads nothing. It sends three messages to the model that is
open and reports the speed the app shows, with the settings and the plan behind it. It is the way to
report what a person sees, on any device the app runs on: a phone's app answers here through "Serve on
the network". URL defaults to http://127.0.0.1:8765.

Environment: BMOE_CLI (the binary; else build/bin, then an installed one, then a build), N_PREDICT
(256), BENCH_RUNS (4; 3 skips the long prompt, 2 the --overlap row, 1 leaves the first load alone),
BENCH_SETTLE (30 seconds between loads), BENCH_OUT (.bench-report), BMOE_API_KEY.
"""
import ctypes
import json
import os
import platform
import random
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_URL = "http://127.0.0.1:8765"
# The prompt of every table in the README (docs/benchmark-method.md).
PROMPT = ("Write a long detailed essay about the history of computing including its origins its key milestones "
          "the people involved and the future directions of the field")
# The context the server opens a model with. bmoe-cli's own default is far smaller, and a smaller one
# leaves more memory for the model: rows of the two would not compare.
CONTEXT = 16384
# A short prompt times little more than the start of a pass; this many tokens time the reading.
LONG_PROMPT_TOKENS = 3000
LONG_PROMPT_MIN_TOKENS = 500
# Past what a drive reads: the figure is the page cache's.
CACHED_MIBS = 30720
SENTENCE_TOKENS = 11  # one of long_prompt's, measured on real vocabularies


def say(text):
    print(text, file=sys.stderr, flush=True)


def fail(text, code=1):
    say("bench-report: " + text)
    sys.exit(code)


def env_int(name, default):
    text = os.environ.get(name, "")
    if not text:
        return default
    if not text.isdigit():
        fail("%s must be a whole number, not '%s'" % (name, text), 2)
    return int(text)


def output_of(*cmd):
    """What a system tool prints, or "" where it is missing or fails: a fact left out, never an error."""
    try:
        done = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=30)
        return done.stdout.decode("utf-8", "replace").strip() if done.returncode == 0 else ""
    except (OSError, subprocess.SubprocessError):
        return ""


def file_text(path):
    try:
        return Path(path).read_text(encoding="utf-8", errors="replace").replace("\0", "").strip()
    except OSError:
        return ""


def long_prompt(tokens):
    """Plain sentences, the same ones on every machine, about `tokens` long. Varied words rather than one
    paragraph repeated: a repeated one routes to the same few experts and is guessed by an n-gram draft."""
    rng = random.Random(1)
    words = [
        "The first The second A small An early One careful Every later This quiet That large".split(" "),
        "engineer machine library river market teacher signal garden bridge ship printer doctor".split(),
        "carried measured described repaired crossed counted followed opened painted recorded".split(),
        "seven twelve several many forty few nineteen a-hundred countless three".split(),
        "letters circuits maps stones engines samples windows journeys numbers instruments".split(),
        "before the winter|near the harbour|for the council|without a plan|across the valley|in the archive"
        "|after the meeting|under the old roof".split("|"),
    ]
    starts = ["%s %s" % (words[0][i], words[0][i + 1]) for i in range(0, len(words[0]) - 1, 2)]
    out, size = [], 0
    while size + SENTENCE_TOKENS <= tokens:
        pick = [starts[int(rng.random() * len(starts))]] + [w[int(rng.random() * len(w))] for w in words[1:]]
        out.append(" ".join(pick) + ".")
        size += SENTENCE_TOKENS
    return " ".join(out) + "\n\nWrite a long detailed essay about the text above."


def long_prompt_size(n_ctx, n_predict):
    room = (n_ctx - n_predict) * 3 // 4  # the template, and a margin for a vocabulary that cuts words finer
    size = min(LONG_PROMPT_TOKENS, room)
    return size if size >= LONG_PROMPT_MIN_TOKENS else 0


def without_folders(text):
    """A report is public: a path in a setting keeps the file's name and loses the folders."""
    text = str(text)
    is_path = re.match(r"^(/|~|\.{1,2}[/\\]|[A-Za-z]:[/\\]|\\\\)", text)
    return re.split(r"[/\\]", text.rstrip("/\\"))[-1] if is_path else text


def number(value, digits=1, missing="n/a"):
    try:
        return "%.*f" % (digits, float(value))
    except (TypeError, ValueError):
        return missing


def table(head, rows):
    lines = ["| " + " | ".join(head) + " |", "|" + "|".join(["---"] + ["---:"] * (len(head) - 1)) + "|"]
    lines += ["| " + " | ".join(str(c).replace("|", "/") for c in row) + " |" for row in rows]
    return lines


# --- the machine ---------------------------------------------------------------------------------


def total_memory():
    if os.name == "nt":
        class Status(ctypes.Structure):
            _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [
                (n, ctypes.c_ulonglong) for n in ("total", "avail", "page", "page_avail", "virt", "virt_avail", "ext")]
        status = Status()
        status.length = ctypes.sizeof(status)
        return status.total if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) else 0
    if sys.platform == "darwin":
        return int(output_of("sysctl", "-n", "hw.memsize") or 0)
    m = re.search(r"^MemTotal:\s*(\d+)", file_text("/proc/meminfo"), re.M)
    return int(m.group(1)) * 1024 if m else 0


def processor():
    if os.name == "nt":
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0") as key:
                return winreg.QueryValueEx(key, "ProcessorNameString")[0].strip()
        except OSError:
            return platform.processor()
    if sys.platform == "darwin":
        return output_of("sysctl", "-n", "machdep.cpu.brand_string")
    m = re.search(r"^model name\s*: (.*)", file_text("/proc/cpuinfo"), re.M)
    # An arm64 board usually names no processor there; the device tree names the board.
    return m.group(1).strip() if m else file_text("/sys/firmware/devicetree/base/model")


def system():
    if os.name == "nt":
        build = platform.version()  # 10.0.<build>: Windows 11 kept the 10, and starts at build 22000
        number_ = build.split(".")[-1]
        return "Windows %s (%s)" % ("11" if number_.isdigit() and int(number_) >= 22000 else platform.release(), build)
    if sys.platform == "darwin":
        return "macOS " + platform.mac_ver()[0]
    m = re.search(r'^PRETTY_NAME="?([^"\n]+)', file_text("/etc/os-release"), re.M)
    return "%sLinux %s" % (m.group(1) + ", " if m else "", platform.release())


def drive(path):
    """The model of the drive a file is on, "" where the system does not say."""
    path = os.path.realpath(path)
    if os.name == "nt":
        letter = os.path.splitdrive(path)[0].rstrip(":")
        if not re.match(r"^[A-Za-z]$", letter):
            return ""
        return output_of("powershell", "-NoProfile", "-Command",
                         "(Get-Partition -DriveLetter %s | Get-Disk).FriendlyName" % letter)
    if sys.platform == "darwin":
        def info(dev, field):
            m = re.search(r"^ *%s: *(.*)" % field, output_of("diskutil", "info", dev), re.M)
            return m.group(1).strip() if m else ""
        lines = output_of("df", path).splitlines()
        dev = lines[-1].split()[0] if lines else ""
        # An APFS volume names no media; the container it is part of (or the store behind it) does.
        for d in (dev, info(dev, "Part of Whole"), info(dev, "APFS Physical Store")):
            name = info(d, "Device / Media Name") if d else ""
            if name:
                return name
        return ""
    lines = output_of("df", "--output=source", path).splitlines()
    block = os.path.basename(os.path.realpath(lines[-1])) if lines else ""
    # nvme0n1p2 and mmcblk0p1 are partitions of nvme0n1 and mmcblk0, sda1 of sda.
    block = re.sub(r"(?<=\d)p\d+$", "", block) if re.search(r"\dp\d+$", block) else re.sub(r"\d+$", "", block)
    return file_text("/sys/block/%s/device/model" % block) or block


def model_bytes(model):
    """The whole model: a split one is one model, whichever shard was named."""
    m = re.match(r"^(.*)-\d+-of-(\d+)\.gguf$", model.name)
    shards = model.parent.glob("*-of-%s.gguf" % m.group(2)) if m else [model]
    return sum(s.stat().st_size for s in shards if not m or s.name.startswith(m.group(1) + "-"))


def machine_table(cpu, threads, ram_bytes, devices, storage, os_name):
    ram = "%.0f GiB" % (ram_bytes / 1024 ** 3) if ram_bytes else ""
    row = [cpu, threads or "", ram, devices, storage, os_name]
    return ["**Machine**", ""] + table(["CPU", "CPU threads", "RAM", "Devices", "Storage", "OS"],
                                       [[c or "n/a" for c in row]])


def details(title, lines):
    return ["", "<details><summary>%s</summary>" % title, "", "```"] + lines + ["```", "", "</details>"]


def publish(lines, out, name, attach):
    text = "\n".join(lines) + "\n"
    out.mkdir(parents=True, exist_ok=True)
    report = out / (name + ".report.md")
    report.write_text(text, encoding="utf-8")
    say("")
    print("<!-- paste everything below into the issue -->")
    print(text)
    say("Saved as %s" % report)
    if attach:
        say("Attach to the issue: %s" % ", ".join(str(a) for a in attach))


# --- bmoe-cli, the protocol ----------------------------------------------------------------------


def find_cli():
    if os.environ.get("BMOE_CLI"):
        cli = Path(os.environ["BMOE_CLI"]).expanduser()
        if os.name == "nt" and not cli.exists():
            # A Git Bash path (/c/Users/...) names a drive no Windows program knows.
            cli = Path(re.sub(r"^[/\\]([A-Za-z])[/\\]", r"\1:/", str(cli)))
        return cli if cli.is_file() else fail("BMOE_CLI names no file: %s" % cli, 2)
    exe = "bmoe-cli.exe" if os.name == "nt" else "bmoe-cli"
    places = [ROOT / "build/bin" / exe, ROOT / "build/bin/Release" / exe]
    if shutil.which(exe):
        places.append(Path(shutil.which(exe)))
    if os.name == "nt":
        places += [Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / d / exe for d in ("BigMoeOnEdge", "bmoe-cli")]
    for p in places:
        if p.is_file():
            return p
    build = ROOT / "scripts/build-host.sh"
    if os.name == "nt" or not build.is_file():
        fail("no bmoe-cli found: install the app, or set BMOE_CLI to the one of a release archive")
    say("no bmoe-cli found, building one...")
    if subprocess.run(["bash", str(build)], stdout=sys.stderr).returncode:
        fail("the build failed")
    return ROOT / "build/bin" / exe


def read_csv(path):
    """The settings and the totals a run wrote, by name (docs/telemetry.md)."""
    header, summary = {}, {}
    for line in file_text(path).splitlines():
        if line.startswith("# summary"):
            summary = dict(re.findall(r"(\S+)=(\S*)", line))
        elif line.startswith("#"):
            header.update(re.findall(r"(\S+)=(\S*)", line))
    return header, summary


def plan_lines(log):
    """The plan a run printed. The record's path is dropped and the model's masked."""
    keep = []
    for line in log.splitlines():
        if re.match(r"^plan: (predicted|this model's routing read from)", line):
            continue
        if line.startswith("plan:"):
            keep.append(line)
        elif line.startswith("  bmoe-cli -m "):
            words = re.sub(r"^  bmoe-cli -m .*?\.gguf", "  bmoe-cli -m MODEL.gguf", line).split(" ")
            keep.append(" ".join(without_folders(w) for w in words))
    return keep or ["(no plan lines in the log)"]


def answer_rate(summary):
    """Tokens a second as a person waits for them. The CSV's tok/s is the decode's alone: a draft's own time
    stands beside it, and a run with a draft would read faster than it is."""
    try:
        # From the rate, not from s/tok: it is written with more digits.
        return 1 / (1 / float(summary["tok/s"]) + max(0.0, float(summary.get("mtp_draft_s/tok", 0))))
    except (KeyError, ValueError, ZeroDivisionError):
        return None


def device_cache(log):
    """What a cache of experts on a device did: llama.cpp keeps that count, and says it in the log alone."""
    m = re.search(r"llama_moe_cache: ubatch <= \d+: .*?hit rate = ([\d.]+)%, uploaded = ([\d.]+) MiB", log)
    return "device cache hit %s%%, %.0f MiB of experts copied to it" % (m.group(1), float(m.group(2))) if m else ""


def storage_rate(log):
    """One lane at the request size nearest the expert stream's 512 KiB, from the engine's own probe: one
    method on every system, and the page cache is not in it."""
    line = re.search(r"^plan: storage:.*", log, re.M)
    rates = [(int(k), int(r)) for k, r in re.findall(r"(\d+) KiB: 1 lane (\d+) MiB/s", line.group(0) if line else "")]
    if not rates:
        return ""
    kib, rate = min(rates, key=lambda x: abs(x[0] - 512))
    return "%d MiB/s at %d KiB" % (rate, kib)


def run_cli(argv):
    given = Path(argv[0]).expanduser()
    model, flags = given, argv[1:]
    if not model.is_file():
        fail("no such file: %s" % model, 2)
    n_predict, settle = env_int("N_PREDICT", 256), env_int("BENCH_SETTLE", 30)
    runs_wanted = env_int("BENCH_RUNS", 4)
    out = Path(os.environ.get("BENCH_OUT") or ROOT / ".bench-report").resolve()
    routing = out / "routing"
    routing.mkdir(parents=True, exist_ok=True)
    # A record kept from an earlier invocation would make the first load a second one.
    for old in list(routing.glob("*.routing")) + list(routing.glob("*.knobs")):
        old.unlink()
    cli = find_cli()
    version = (output_of(str(cli), "--version").splitlines() or ["unknown"])[0]
    say("measuring with %s (%s)" % (cli, version))
    context = [] if {"-c", "--ctx-size"} & set(flags) else ["-c", str(CONTEXT)]

    runs, left_out = [], []

    def run(label, prompt, extra=(), optional=False):
        if runs and settle:
            # A process's locked memory comes back in the seconds after it exits: a plan made before
            # that sees a machine with gigabytes less than it has.
            say("waiting %d s for the last run's memory to return" % settle)
            time.sleep(settle)
        name = "%s.auto%d" % (model.stem, len(runs) + 1)
        csv, log = out / (name + ".csv"), out / (name + ".log")
        if csv.exists():
            csv.unlink()
        say("run %d: %s, %d tokens" % (len(runs) + 1, label, n_predict))
        cmd = [str(cli), "-m", str(model), "--chatml", "-n", str(n_predict), "--auto", "--plan-explain", *context,
               *extra, "--routing-dir", str(routing), "--csv", str(csv), *flags, "-p", prompt]
        with open(log, "wb") as f:
            code = subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT).returncode
        header, summary = read_csv(csv)
        if code or not summary:
            why = "bmoe-cli ended with code %d and %s, see %s" % (code, "a result" if summary else "no result", log)
            if not optional:
                fail(why)
            # The rows measured so far stand without it.
            say("%s: %s" % (label, why))
            errors = [x for x in file_text(log).splitlines() if x.strip()] or ["nothing in the log"]
            left_out.append("%s: not measured, the run ended with code %d (`%s`)" % (
                label, code, errors[-1].replace(str(model), model.name)[:200]))
            return None
        runs.append({"label": label, "csv": csv, "log": file_text(log), "h": header, "s": summary})
        return runs[-1]

    first = last = run("first load", PROMPT)
    if runs_wanted >= 2:
        last = run("on the record", PROMPT)
    streams = last["h"].get("moe_stream") == "1"
    if runs_wanted >= 3 and streams:
        run("on the record, --overlap", PROMPT, ["--overlap"], optional=True)
    long_size = long_prompt_size(int(first["h"].get("n_ctx", 0)), n_predict)
    if runs_wanted >= 4 and long_size:
        run("on the record, long prompt", long_prompt(long_size), optional=True)

    def layers(r):
        m = re.search(r"^plan:   gpu-layers\s+(\S+)", r["log"], re.M)
        for flag in ("--gpu-layers", "-ngl"):
            if flag in flags[:-1]:
                return flags[flags.index(flag) + 1]
        return m.group(1) if m else "0"  # a plan that places none has no line for it

    devices = []
    for name in re.findall(r"^plan: device (\S+?)(?: \([^)]*\))?:", first["log"], re.M):
        if name not in devices and name != "CPU":
            devices.append(name)
    storage = ", ".join(x for x in (drive(str(model)), storage_rate(first["log"])) if x)
    revision = output_of("git", "-C", str(ROOT), "rev-parse", "--short", "HEAD") if ROOT in cli.parents else ""
    lines = machine_table(processor(), os.cpu_count(), total_memory(), ", ".join(devices) or "none", storage, system())
    lines += ["", "**Run**: `bmoe-cli --auto`, engine %s%s, model `%s` (%.1f GiB, arch `%s`), %d tokens per run. Speeds include drafting." % (
        version, " (%s)" % revision if revision else "", model.name, model_bytes(model) / 1024 ** 3,
        first["h"].get("arch", "?"), n_predict)]
    lines += ["Settings given by hand: %s." % (
        "`%s`" % " ".join(without_folders(f) for f in flags) if flags else "none, the row compares with the table"), ""]
    lines += table(
        ["Run", "Answer tok/s", "Prompt tok/s", "Prompt tokens", "Load s", "Context", "Batch width",
         "Layers on a device", "Threads"],
        [[r["label"], number(answer_rate(r["s"]), 2), number(r["s"].get("prefill_tps")), r["s"].get("n_prompt", "n/a"),
          number(r["s"].get("load_s")), r["h"].get("n_ctx", "n/a"), r["h"].get("n_ubatch", "n/a"), layers(r),
          r["h"].get("threads", "n/a")] for r in runs])
    streamed = [r for r in runs if r["h"].get("moe_stream") == "1"]
    if streamed:
        def per_token(s):
            tokens = float(s.get("tokens") or 0)
            return "%.0f MiB" % (float(s.get("read_MiB") or 0) / tokens) if tokens else "n/a"
        lines += ["", "Experts streamed from storage:", ""]
        lines += table(
            ["Run", "k", "Cache", "Cache hit", "Flash/token", "Read lanes", "Overlap", "Stall s/tok", "Compute s/tok",
             "majflt/tok", "Experts dropped"],
            [[r["label"], r["h"].get("n_expert_used", "n/a"), "%s MiB" % number(r["s"].get("cache_budget_MiB"), 0),
              number(r["s"].get("cache_hit_pct")) + "%", per_token(r["s"]), r["h"].get("io_threads", "n/a"),
              "on" if r["h"].get("overlap") == "1" else "off", r["s"].get("stall_s/tok", "n/a"),
              r["s"].get("compute_s/tok", "n/a"), r["s"].get("majflt/tok", "n/a"),
              r["s"].get("experts_dropped", "n/a")] for r in streamed])
    lines.append("")
    for r in runs:
        said = ["`%s`" % x for x in re.findall(r"^(?:mode:|plan: predicted).*", r["log"], re.M)]
        drafted = int(float(r["s"].get("mtp_drafted") or 0))
        if drafted:
            said.append("%s of %d draft tokens accepted, %s tok/s without the drafting" % (
                r["s"].get("mtp_accepted", "n/a"), drafted, number(r["s"].get("tok/s"), 2)))
        said += [x for x in [device_cache(r["log"])] if x]
        lines += ["- %s: %s" % (r["label"], "; ".join(said) or "no mode line in the log")]
    lines += ["- " + x for x in left_out]

    # A plan that saw much less memory than the first measured a machine still giving it back.
    def available(r):
        m = re.search(r"^plan: machine \d+ cores, (\d+) MiB available", r["log"], re.M)
        return int(m.group(1)) if m else 0
    for r in runs[1:]:
        if available(first) and 0 < available(r) * 10 < available(first) * 7:
            lines += ["", "**Note:** \"%s\" planned on %d MiB available where the first load saw %d, so its row is a "
                      "starved plan. Run again with a longer `BENCH_SETTLE` (%d seconds here)." % (
                          r["label"], available(r), available(first), settle)]
    for r in runs:
        lines += details("Plan, %s" % r["label"], plan_lines(r["log"]))
    publish(lines, out, model.stem, [r["csv"] for r in runs])


# --- the app or a server, as a person set it -------------------------------------------------------


class Refused(Exception):
    """The server's reason not to answer something the report can do without."""


class Server:
    def __init__(self, url, key):
        self.url, self.key = url.rstrip("/"), key

    def ask(self, path, body=None, optional=False):
        headers = {"Content-Type": "application/json"}
        if self.key:
            headers["Authorization"] = "Bearer " + self.key
        data = None if body is None else json.dumps(body).encode()
        # An answer takes as long as it takes: only a question about the server is given a limit.
        limit = 20 if body is None else None
        try:
            # Straight to the address given: a proxy set for the internet does not reach this machine.
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            with opener.open(urllib.request.Request(self.url + path, data, headers), timeout=limit) as r:
                return json.loads(r.read().decode("utf-8"))
        except urllib.error.HTTPError as e:
            text = e.read().decode("utf-8", "replace")
            try:
                error = json.loads(text).get("error", text)
                text = error.get("message", str(error)) if isinstance(error, dict) else str(error)
            except ValueError:
                pass
            if e.code == 401:
                text += " (pass --api-key, or set BMOE_API_KEY)"
            why = "%s answered %d: %s" % (path, e.code, text)
            if optional:
                raise Refused(why)
            fail(why)
        except (OSError, ValueError) as e:
            fail("nothing answers at %s (%s). Open the app and load a model, or pass the address it shows"
                 % (self.url, getattr(e, "reason", e)))


def run_app(url, key):
    server = Server(url, key)
    n_predict = env_int("N_PREDICT", 256)
    out = Path(os.environ.get("BENCH_OUT") or ROOT / ".bench-report").resolve()
    info = server.ask("/api/info")
    if info.get("state") != "ready" or not info.get("model"):
        fail("no model is open (the state is \"%s\"): load one the way you want it measured, then run this again"
             % info.get("state", "unknown"))
    if info.get("generating"):
        fail("the model is answering: run this again when it is done")
    model, host = info["model"], info.get("host", {})
    config = server.ask("/api/config")
    plan = server.ask("/api/plan?cached=1")
    # Only the plan this load ran on: the last one measured can be of other settings.
    if not plan.get("from_last_load"):
        plan = {}
    values = config.get("values", {})

    # Each message starts differently from every one before it, so none finds its start in the context.
    stamp = time.strftime("%H%M%S")
    asked, left_out = [("message 1", PROMPT), ("message 2", PROMPT)], []
    size = long_prompt_size(int(model.get("n_ctx") or 0), n_predict)
    if size:
        asked.append(("long message", long_prompt(size)))
    answers = []
    for i, (label, prompt) in enumerate(asked, 1):
        say("%d of %d, %s: up to %d tokens" % (i, len(asked), label, n_predict))
        try:
            reply = server.ask("/v1/chat/completions", {
                "messages": [{"role": "user", "content": "%s-%d. %s" % (stamp, i, prompt)}],
                "max_tokens": n_predict, "stream": False}, optional=label == "long message")
        except Refused as e:
            say(str(e))
            left_out.append("%s: not measured, %s" % (label, e))
            continue
        summary = reply.get("bmoe", {}).get("summary")
        if not summary or summary.get("cancelled"):
            fail("%s was stopped, or the server sent no timings" % label)
        answers.append((label, summary))

    # What the server says of its machine; what only this one can say is added when they are the same.
    # A phone forwarded to a local port is on 127.0.0.1 too, so the memory decides, not the address.
    ram = int(host.get("ram_total_mib") or 0) * 1024 ** 2
    here = ram and abs(total_memory() - ram) < ram * 0.02 and os.cpu_count() == host.get("cpu_threads")
    seen = plan.get("devices", [])
    named = ["%s (%s)" % (d.get("description") or d.get("name"), d.get("backend") or d.get("name"))
             for d in seen if not d.get("cpu")]
    cpu = next((d.get("description", "") for d in seen if d.get("cpu")), "")
    rate = plan.get("host", {}).get("storage_mibs") or 0
    if rate > CACHED_MIBS:
        rate = 0
    model_path = str(model.get("path", ""))
    storage = ", ".join(x for x in (drive(model_path) if here and model_path else "",
                                    "%.0f MiB/s" % rate if rate else "") if x)
    lines = machine_table(processor() if here else cpu, host.get("cpu_threads"), ram,
                          ", ".join(named) or "none" if seen else "", storage, system() if here else "")
    lines += ["", "**Run**: the app or server as it was set, engine %s, model `%s` (arch `%s`), automatic plan %s, "
              "up to %d tokens an answer. Speeds are the ones the app shows, drafting included." % (
                  info.get("version", "?"), without_folders(model.get("name", "?")), model.get("arch", "?"),
                  "on" if config.get("auto_plan") else "off", n_predict)]
    by_hand = [without_folders(p) for k in config.get("user_keys", []) if k not in ("model", "api-key")
               for p in [" ".join(without_folders(w) for w in str(config.get("flags", {}).get(k, "")).split(" "))] if p]
    lines += ["Settings given by hand: %s." % ("`%s`" % " ".join(by_hand) if by_hand else "none"), ""]
    lines += table(
        ["Message", "Answer tok/s", "Prompt tok/s", "Prompt tokens", "First word after s", "Tokens written", "Context",
         "Batch width", "Layers on a device", "Threads"],
        [[label, number(s.get("tok_s"), 2), number(s.get("prefill_tps")), s.get("n_prompt", "n/a"),
          number(s.get("ttft_s")), s.get("tokens", "n/a"), model.get("n_ctx", "n/a"), values.get("ubatch", "n/a"),
          values.get("gpu-layers", "n/a"), model.get("compute_threads", "n/a")] for label, s in answers])
    if model.get("streaming"):
        def per_token(s):
            return "%.0f MiB" % (s.get("read_mib", 0) / s["tokens"]) if s.get("tokens") else "n/a"
        lines += ["", "Experts streamed from storage:", ""]
        lines += table(["Message", "k", "Cache", "Cache hit", "Flash/token", "Stall s/tok", "Compute s/tok"],
                       [[label, model.get("n_expert_used", "n/a"), "%s MiB" % number(s.get("cache_budget_mib"), 0),
                         number(s.get("cache_hit_pct")) + "%", per_token(s), number(s.get("stall_s_tok"), 3),
                         number(s.get("compute_s_tok"), 3)] for label, s in answers])
    if any(s.get("mtp_drafted") for _, s in answers):
        lines += ["", "Draft tokens accepted: " + ", ".join(
            "%s %d of %d" % (label, s.get("mtp_accepted", 0), s.get("mtp_drafted", 0)) for label, s in answers) + "."]
    lines += [""] * bool(left_out) + ["- " + x for x in left_out]
    predicted = plan.get("predicted", {}).get("s_per_token")
    if predicted:
        lines += ["", "The plan expected %.2f tok/s." % (1 / predicted)]
    if plan.get("explain"):
        lines += details("Plan the model was loaded with", plan_lines("\n".join(
            x if x.startswith(("plan:", "  bmoe-cli")) else "plan: " + x for x in plan["explain"].splitlines())))
    else:
        lines += ["", "No plan is held for this load."]
    publish(lines, out, Path(without_folders(model.get("name", "model"))).stem + ".app", [])


def main():
    argv = sys.argv[1:]
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace")  # a Windows console's own set lacks some
    if not argv or argv[0] in ("-h", "--help"):
        print(__doc__)
        return 0 if argv else 2
    if argv[0] != "--app":
        run_cli(argv)
        return 0
    url, key, rest = DEFAULT_URL, os.environ.get("BMOE_API_KEY", ""), argv[1:]
    while rest:
        arg = rest.pop(0)
        if arg == "--api-key" and rest:
            key = rest.pop(0)
        elif re.match(r"^https?://", arg):
            url = arg
        else:
            fail("--app takes an address (http://...) and --api-key KEY, not '%s'. A setting is changed in the app"
                 % arg, 2)
    run_app(url, key)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
