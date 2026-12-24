#!/usr/bin/env python3
"""Memory guard for BigMoeOnEdge experiments.

Watches MemAvailable (system) and, separately, the experiment's VmSwap, every
250 ms by default, and escalates as memory falls. All bounds are in MiB and are
compared with <=, because MemAvailable falls:

    ok     > 3584
    warn   <= 3584   (one line per level change)
    stop   <= 3328   (write the stop file, terminate the experiment)
    floor  <= 3072   (the hard safety floor, 3 GiB: terminate and exit 4)

The order of the checks is the point: the floor is tested first, then the stop
line, then the warning. Testing the stop line before the warning would make the
warning unreachable (3328 < 3584).

VmSwap is read from /proc/<pid>/status, never from /usr/bin/time -v: Linux does
not maintain ru_nswap, so `Swaps: 0` there proves nothing.

Usage:
    mem_guard.py --stop-file /tmp/AB_STOP --log guard.csv -- ./bmoe-cli ...   # run + guard
    mem_guard.py --pid 1234 --stop-file /tmp/AB_STOP                          # monitor only
    mem_guard.py --self-test                                                  # boundary tests

Exit codes: 0 the child finished (or nothing was wrong), 3 forced stop at the
stop line, 4 forced stop at the hard floor, 5 refused (a previous stop file
exists).
"""
import argparse
import os
import signal
import subprocess
import sys
import tempfile
import time

DEFAULT_INTERVAL_S = 0.25
WARN_MIB = 3584
STOP_MIB = 3328
FLOOR_MIB = 3072

OK, WARN, STOP, FLOOR = "ok", "warn", "stop", "floor"
STOP_RC, FLOOR_RC, REFUSED_RC = 3, 4, 5


def level(mem_available_mib, warn=WARN_MIB, stop=STOP_MIB, floor=FLOOR_MIB):
    """The safety level for a MemAvailable reading. Descending, as memory falls."""
    if mem_available_mib <= floor:
        return FLOOR
    if mem_available_mib <= stop:
        return STOP
    if mem_available_mib <= warn:
        return WARN
    return OK


def should_terminate(lv):
    return lv in (STOP, FLOOR)


def read_meminfo(path="/proc/meminfo"):
    """The kernel's fields, in kB, by name."""
    out = {}
    with open(path) as f:
        for line in f:
            k, v = line.split(":", 1)
            out[k] = int(v.split()[0])
    return out


def mem_available_mib(mi):
    return mi.get("MemAvailable", 0) / 1024.0


def swap_free_mib(mi):
    return mi.get("SwapFree", 0) / 1024.0


def vms_swap_mib(pid):
    """The process's own swapped-out memory, from VmSwap. -1 when unknown."""
    if not pid:
        return -1.0
    try:
        with open(f"/proc/{pid}/status") as f:
            for line in f:
                if line.startswith("VmSwap:"):
                    return int(line.split()[1]) / 1024.0
    except OSError:
        pass
    return -1.0


def terminate(child, timeout):
    """SIGTERM the child's whole group, then SIGKILL after `timeout` seconds."""
    if child.poll() is not None:
        return
    try:
        os.killpg(child.pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    try:
        child.wait(timeout)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(child.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        child.wait()


def run_guard(ns):
    """The sampling loop. Returns the exit code described in the module docstring."""
    if ns.stop_file and os.path.exists(ns.stop_file):
        print(f"mem-guard: refusing to start: {ns.stop_file} exists (a previous forced stop). "
              "Remove it deliberately before a new experiment.", file=sys.stderr)
        return REFUSED_RC
    child = None
    pid = ns.pid
    if ns.child:
        child = subprocess.Popen(ns.child, start_new_session=True)
        pid = child.pid
    log = open(ns.log, "w", buffering=1) if ns.log else None
    if log:
        log.write("t_s,mem_available_mib,vms_swap_mib,swap_free_mib,level\n")
    t0 = time.monotonic()
    last = None
    rc = 0
    try:
        while True:
            if ns.simulate_memavailable is not None:
                ma, sf = float(ns.simulate_memavailable), -1.0
            else:
                mi = read_meminfo()
                ma, sf = mem_available_mib(mi), swap_free_mib(mi)
            vs = vms_swap_mib(pid)
            lv = level(ma)
            t = time.monotonic() - t0
            if log:
                log.write(f"{t:.3f},{ma:.1f},{vs:.1f},{sf:.1f},{lv}\n")
            if lv != last:
                print(f"mem-guard: t={t:6.2f}s MemAvailable={ma:.1f} MiB VmSwap={vs:.1f} MiB "
                      f"SwapFree={sf:.1f} MiB -> {lv}")
                last = lv
            if should_terminate(lv):
                rc = FLOOR_RC if lv == FLOOR else STOP_RC
                if ns.stop_file:
                    with open(ns.stop_file, "w") as f:
                        f.write(f"{lv} at MemAvailable={ma:.1f} MiB\n")
                if child:
                    terminate(child, ns.term_timeout)
                break
            if child and child.poll() is not None:
                rc = child.returncode or 0
                break
            time.sleep(ns.interval)
    finally:
        if log:
            log.close()
        if child and child.poll() is None:
            terminate(child, ns.term_timeout)
    return rc


def self_test():
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("[PASS] " if ok else "[FAIL] ") + what)
        if not ok:
            fails += 1

    # Ordering and direction.
    check(WARN_MIB > STOP_MIB > FLOOR_MIB,
          f"thresholds descend: warn {WARN_MIB} > stop {STOP_MIB} > floor {FLOOR_MIB} MiB")
    check(level(STOP_MIB) == STOP and level(WARN_MIB) == WARN,
          "at 3328 the level is stop, not warn (the order of the checks is the fix)")
    check(DEFAULT_INTERVAL_S == 0.25, "the default sampling interval is 250 ms")

    # At, above and below every bound.
    for ma, want in [(3585, OK), (3584, WARN), (3583, WARN),
                     (3329, WARN), (3328, STOP), (3327, STOP),
                     (3073, STOP), (3072, FLOOR), (3071, FLOOR)]:
        check(level(ma) == want, f"MemAvailable {ma} MiB -> {want} (got {level(ma)})")
    check(not should_terminate(WARN) and should_terminate(STOP) and should_terminate(FLOOR),
          "forced stop at stop and floor, never at warn")

    # MemAvailable and VmSwap parsed separately, from a fixture, not from /usr/bin/time.
    with tempfile.NamedTemporaryFile("w", suffix=".meminfo", delete=False) as f:
        f.write("MemTotal: 16226432 kB\nMemAvailable: 3407872 kB\n"
                "SwapTotal: 8388604 kB\nSwapFree: 6185748 kB\n")
        path = f.name
    mi = read_meminfo(path)
    os.unlink(path)
    check(abs(mem_available_mib(mi) - 3328.0) < 1e-9, "MemAvailable parsed in MiB (3407872 kB = 3328 MiB)")
    check(abs(swap_free_mib(mi) - 6040.77) < 0.01, "SwapFree parsed separately from MemAvailable")

    # terminate() really ends a child.
    p = subprocess.Popen(["sleep", "30"], start_new_session=True)
    terminate(p, 5)
    check(p.poll() is not None, "terminate() ends the child process")

    # The loop: 250 ms-capable cadence, separate columns, stop file, forced stop at the floor.
    with tempfile.TemporaryDirectory() as td:
        stop, log = os.path.join(td, "STOP"), os.path.join(td, "guard.csv")
        ns = argparse.Namespace(stop_file=stop, child=["sleep", "30"], pid=None, log=log,
                                interval=0.05, term_timeout=5, simulate_memavailable=1000)
        rc = run_guard(ns)
        check(rc == FLOOR_RC, f"a floor reading returns {FLOOR_RC} (got {rc})")
        check(os.path.exists(stop), "a forced stop writes the stop file")
        rows = open(log).read().strip().splitlines()
        check(rows and rows[0] == "t_s,mem_available_mib,vms_swap_mib,swap_free_mib,level",
              "the log separates MemAvailable and VmSwap columns")
        check(len(rows) >= 2 and rows[-1].endswith(",floor"), "the last sample records the floor")
        # A stop file refuses a new experiment.
        ns2 = argparse.Namespace(stop_file=stop, child=None, pid=None, log=None, interval=0.05,
                                 term_timeout=5, simulate_memavailable=8000)
        check(run_guard(ns2) == REFUSED_RC, "an existing stop file refuses a new experiment")

    # Sampling cadence: a 0.6 s child at 50 ms yields several samples.
    with tempfile.TemporaryDirectory() as td:
        log = os.path.join(td, "cadence.csv")
        ns = argparse.Namespace(stop_file=None, child=["sleep", "0.6"], pid=None, log=log,
                                interval=0.05, term_timeout=5, simulate_memavailable=8000)
        rc = run_guard(ns)
        n = len(open(log).read().strip().splitlines()) - 1
        check(rc == 0 and n >= 6, f"the loop samples every interval ({n} samples in 0.6 s at 50 ms)")

    print("ALL PASS" if not fails else f"FAILURES {fails}")
    return 0 if not fails else 1


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--stop-file", help="created on a forced stop; an existing one refuses a new run")
    ap.add_argument("--log", help="CSV log (t_s, MemAvailable, VmSwap, SwapFree, level)")
    ap.add_argument("--pid", type=int, help="monitor this process (no signal is sent)")
    ap.add_argument("--interval", type=float, default=DEFAULT_INTERVAL_S, help="seconds between samples")
    ap.add_argument("--term-timeout", type=float, default=10.0, help="seconds between SIGTERM and SIGKILL")
    ap.add_argument("--self-test", action="store_true", help="run the boundary tests and exit")
    ap.add_argument("--simulate-memavailable", type=float, help="test only: use this MemAvailable (MiB)")
    ap.add_argument("child", nargs=argparse.REMAINDER, help="command to run and guard (after --)")
    ns = ap.parse_args(argv)
    if ns.child and ns.child[0] == "--":
        ns.child = ns.child[1:]
    if ns.self_test:
        return self_test()
    if not ns.child and not ns.pid:
        ap.error("give a child command (after --) or --pid")
    return run_guard(ns)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
