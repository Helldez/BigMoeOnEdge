#!/usr/bin/env bash
# scripts/bench-report.py, for the command every page and report names. It finds the Python to run it.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
for PY in python3 python py; do
    # Run, not only looked up: Windows has a "python3" that opens a shop.
    if "$PY" -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
        exec "$PY" "$HERE/bench-report.py" "$@"
    fi
done
echo "bench-report: Python 3.8 or newer is needed (https://www.python.org/downloads/)" >&2
exit 1
