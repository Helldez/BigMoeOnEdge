"""scripts/bench-report.py on a tiny model, both ways: over bmoe-cli, and over a running server."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import urllib.request

SCRIPT = Path(__file__).resolve().parent.parent / "scripts" / "bench-report.py"


def report(args, out, **env):
    run = subprocess.run([sys.executable, str(SCRIPT), *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                         env=dict(os.environ, BENCH_OUT=str(out), BENCH_SETTLE="0", N_PREDICT="8", **env), timeout=120)
    text, said = run.stdout.decode("utf-8"), run.stderr.decode("utf-8", "replace")
    assert run.returncode == 0, said + text
    # What is pasted in public names files, never the folders they are in.
    assert str(out) not in text and out.name not in text, text
    return text


def ask(port, path):
    request = urllib.request.Request("http://127.0.0.1:%d%s" % (port, path), headers={"Authorization": "Bearer fixture"})
    with urllib.request.urlopen(request, timeout=10) as r:
        return json.loads(r.read())


def main():
    cli, server, model = sys.argv[1:]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        root = Path(tmp).resolve() / "private folder"
        root.mkdir()
        text = report([model, "--no-think"], root, BMOE_CLI=cli)
        for part in ("| first load | ", "| on the record | ", "| 16384 | ", "Settings given by hand: `--no-think`",
                     "bmoe-cli -m MODEL.gguf", "Plan, first load"):
            assert part in text, (part, text)
        # A byte is a token to the tiny model, so the long prompt is past its context: said, and the rest stands.
        assert "on the record, long prompt: not measured" in text, text

        port_file = root / "port"
        log = open(root / "server.log", "wb")
        proc = subprocess.Popen([server, "--port", "0", "--port-file", str(port_file), "--data-dir", str(root / "data"),
                                 "--api-key", "fixture", "-m", model, "-c", "4096"], stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 90

            def wait(ready):
                while True:
                    try:
                        if ready():
                            return
                    except (OSError, ValueError):
                        pass  # not listening yet, or still starting
                    assert proc.poll() is None and time.monotonic() < deadline, "the server did not get ready"
                    time.sleep(0.1)
            wait(lambda: port_file.exists() and port_file.read_text().strip())
            port = int(port_file.read_text())
            # The model named at launch loads by itself.
            wait(lambda: ask(port, "/api/info").get("state") == "ready")
            text = report(["--app", "http://127.0.0.1:%d" % port, "--api-key", "fixture"], root)
            for part in ("| message 1 | ", "| message 2 | ", "| 4096 | ", "`--ctx-size 4096`",
                         "long message: not measured", "Plan the model was loaded with"):
                assert part in text, (part, text)
            assert "fixture" not in text, text
        except Exception:
            print((root / "server.log").read_text(encoding="utf-8", errors="replace")[-4000:])
            raise
        finally:
            proc.terminate()
            proc.wait(timeout=20)
            log.close()


if __name__ == "__main__":
    main()
