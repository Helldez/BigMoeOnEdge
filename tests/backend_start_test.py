"""A driver that closes both pipes and hangs must leave a usable, visibly degraded server."""
import http.client
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


def request(port, path, key=False):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=4)
    try:
        conn.request("GET", path, headers={"X-Api-Key": "fixture"} if key else {})
        reply = conn.getresponse()
        body = json.loads(reply.read())
        if body.get("code") == "starting":
            assert reply.getheader("Retry-After") == "1"
        return reply.status, body
    finally:
        conn.close()


def start(root, server, module, attempt, expect_probe):
    port_file = root / f"port-{attempt}"
    log = root / f"start-{attempt}.log"
    args = [server, "--port", "0", "--port-file", port_file, "--data-dir", root / "data",
            "--log-file", log, "--api-key", "fixture"]
    env = os.environ.copy()
    env.pop("GGML_BACKEND_PATH", None)
    proc = subprocess.Popen(args, cwd=root, env=env)
    try:
        deadline = time.monotonic() + 20
        while not port_file.exists():
            assert proc.poll() is None and time.monotonic() < deadline, "no bound port"
            time.sleep(0.025)
        port = int(port_file.read_text())
        saw_probe = False
        while True:
            status, body = request(port, "/health")
            assert status == 503, (status, body)
            if body["code"] == "no_model":
                break
            assert body["code"] == "starting" and time.monotonic() < deadline, body
            if not saw_probe and body.get("probing") and body["module"] == module:
                # Health stays public. The other routes keep their access policy throughout.
                assert request(port, "/api/info")[0] == 401
                assert request(port, "/api/info", key=True)[1]["code"] == "starting"
                saw_probe = True
            time.sleep(0.05)
        assert saw_probe == expect_probe
        status, info = request(port, "/api/info", key=True)
        assert status == 200
        warning, = info["host"]["backend_warnings"]
        assert module in warning and "2 s" in warning and "retry" in warning, warning
        text = log.read_text(encoding="utf-8", errors="replace")
        assert ("probing backend module " + module in text) == expect_probe
        assert "registered CPU" in text and warning in text
        assert request(port, "/api/backends", key=True)[1]["registered"] == ["CPU"]
        assert "loading backend module " + module not in text
    except Exception:
        if log.exists():
            print(log.read_text(encoding="utf-8", errors="replace"))
        raise
    finally:
        proc.terminate()
        proc.wait(timeout=10)


def main():
    server, fixture = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve() / "two words"
        root.mkdir()
        # A private copy with only the host CPU and the test module. Never add
        # the fixture to the directory used by the other gates or a release.
        for lib in server.parent.iterdir():
            if not (lib.name.endswith((".dll", ".dylib", ".so")) or ".so." in lib.name):
                continue
            if lib.name.startswith(("ggml-", "libggml-")) and not lib.name.startswith(
                ("ggml-base", "ggml-cpu", "libggml-base", "libggml-cpu")
            ):
                continue
            shutil.copy2(lib, root)
        binary = shutil.copy2(server, root)
        module = "ggml-rpc.dll" if os.name == "nt" else "libggml-rpc.so"
        shutil.copy2(fixture, root / module)
        start(root, binary, module, 1, True)
        start(root, binary, module, 2, False)
        record, = (root / "data" / "backend-probes").glob("*.state")
        assert record.read_text().strip() == "timeout"
        # An interrupted load overrides even a previously successful probe.
        record.write_text("loading\n")
        start(root, binary, module, 3, True)
        record.unlink()
        start(root, binary, module, 4, True)
        # A replacement at the same path must not inherit the refusal.
        path = root / module
        timestamp = path.stat().st_mtime + 60
        os.utime(path, (timestamp, timestamp))
        start(root, binary, module, 5, True)
        assert len(list((root / "data" / "backend-probes").glob("*.state"))) == 2


if __name__ == "__main__":
    main()
