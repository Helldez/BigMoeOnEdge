"""A backend pack installed by the app is the CLI's too, and one another release left is not loaded."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    cli = sys.argv[1]
    version = subprocess.run([cli, "--version"], stdout=subprocess.PIPE, check=True).stdout.decode().split()[0]
    with tempfile.TemporaryDirectory() as tmp:
        home = Path(tmp).resolve()
        data = home / ("Library/Application Support/BigMoeOnEdge" if sys.platform == "darwin" else "bigmoeonedge")
        env = dict(os.environ, HOME=str(home), XDG_DATA_HOME=str(home))
        for pack, release in (("current", version), ("stale", "0.0.1")):
            folder = data / "backends" / pack
            folder.mkdir(parents=True)
            # Not a library: the loader is asked about it, which is what this test reads, and takes nothing.
            (folder / ("libggml-%s.so" % pack)).write_text("no module")
            (folder / "pack.json").write_text(json.dumps({"id": pack, "version": release, "sha256": ""}))
        run = subprocess.run([cli, "--show-config", "-m", "none.gguf"], env=env, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, timeout=60)
        text = run.stdout.decode("utf-8", "replace")
        assert "libggml-current.so" in text, text
        assert "libggml-stale.so" not in text, text
        assert "backend pack stale (0.0.1) is not this release's" in text, text


if __name__ == "__main__":
    main()
