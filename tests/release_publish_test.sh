#!/usr/bin/env bash
# scripts/release-publish.sh against a stand-in `gh` that plays a release run in steps: what is
# attached when, and with which feed. No network, no token; a dry run (UPLOAD=false) writes the feed
# unsigned and attaches nothing, so `attaching:` lines are what a release would get.
#
#   bash tests/release_publish_test.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${KEEP_WORK:-$(mktemp -d)}"
[ -n "${KEEP_WORK:-}" ] || trap 'rm -rf "$WORK"' EXIT
fail=0
check() { # <what> <command...>
    local what="$1"; shift
    if "$@"; then echo "[PASS] $what"; else echo "[FAIL] $what"; fail=1; fi
}

# The stand-in: each `gh api .../jobs` call is one step of the run; the jobs and the artifacts it
# shows are read from $WORK/steps/<n>.jobs and <n>.artifacts, the last step repeating.
mkdir -p "$WORK/bin" "$WORK/steps"
cat > "$WORK/bin/gh" <<'EOF'
#!/usr/bin/env bash
S="$GH_STUB/steps"; n="$(cat "$GH_STUB/step" 2>/dev/null || echo 1)"
last="$(ls "$S" | sed 's/\..*//' | sort -n | tail -n 1)"; [ "$n" -le "$last" ] || n="$last"
case "$*" in
  api*/jobs*)      cat "$S/$n.jobs"; echo $((n + 1)) > "$GH_STUB/step" ;;
  api*/artifacts*) cat "$S/$n.artifacts" ;;
  "run download"*) name="$(echo "$*" | sed 's/.* -n \([^ ]*\).*/\1/')"; dir="$(echo "$*" | sed 's/.* -D \([^ ]*\).*/\1/')"
                   cat "$GH_STUB/artifacts/$name" | while read -r f; do head -c 64 /dev/urandom > "$dir/$f"; done ;;
  *) echo "stub gh: unexpected: $*" >&2; exit 1 ;;
esac
EOF
chmod +x "$WORK/bin/gh"
mkdir -p "$WORK/artifacts"
echo bmoe-pack-cuda-v9.9.9-linux-aarch64.tar.gz > "$WORK/artifacts/host-pack-cuda-linux-aarch64"
printf '%s\n' bmoe-cli-v9.9.9-linux-x86_64.tar.gz BigMoeOnEdge-v9.9.9-linux-x86_64.AppImage > "$WORK/artifacts/host-linux-x86_64"

# The run as it went for v0.57.1: the pack whose module was cached first, then an archive.
printf '%s\n' queued queued > "$WORK/steps/1.jobs";       : > "$WORK/steps/1.artifacts"
printf '%s\n' completed in_progress > "$WORK/steps/2.jobs"; echo host-pack-cuda-linux-aarch64 > "$WORK/steps/2.artifacts"
printf '%s\n' completed completed > "$WORK/steps/3.jobs";   printf '%s\n' host-pack-cuda-linux-aarch64 host-linux-x86_64 > "$WORK/steps/3.artifacts"

run() { # <mode>: the script in a fresh folder, from a copy of the files it reads
    local dir="$WORK/run-$1"
    mkdir -p "$dir/scripts" "$dir/packaging" "$dir/server"
    cp "$ROOT/scripts/release-publish.sh" "$ROOT/scripts/release-feed.sh" "$ROOT/scripts/make-feed.py" \
        "$ROOT/scripts/install.sh" "$ROOT/scripts/install.ps1" "$dir/scripts/"
    cp "$ROOT/packaging/packs.json" "$dir/packaging/"
    # `watch` plays the run from its start; `final` comes after it, so it sees the last step.
    rm -rf "$dir/assets" "$dir/out" "$dir/fetched.txt"
    if [ "$1" = final ]; then echo 999 > "$WORK/step"; else rm -f "$WORK/step"; fi
    (cd "$dir" && PATH="$WORK/bin:$PATH" GH_STUB="$WORK" TAG=v9.9.9 REPO=o/r RUN_ID=1 RUN_ATTEMPT=1 \
        UPLOAD=false POLL_SECONDS=0 bash scripts/release-publish.sh "$1") > "$WORK/$1.log" 2>&1
}

run watch
attached="$(grep '^attaching:' "$WORK/watch.log" || true)"
check "watch: a pack built before any archive is held, not failed on" \
    test "$(grep -c '^attaching:' <<< "$attached")" -eq 1
check "watch: ...and attached with the first archive" \
    grep -q 'bmoe-pack-cuda-v9.9.9-linux-aarch64.tar.gz.*bmoe-cli\|bmoe-cli.*bmoe-pack-cuda' <<< "$attached"
check "watch: the feed names the pack" grep -q 'bmoe-pack-cuda-v9.9.9-linux-aarch64' "$WORK/run-watch/out/feed.json"

run final
check "final: everything the run has, once" test "$(grep -c '^attaching:' "$WORK/final.log")" -eq 1

# A run with nothing but packs: watch holds them to the end, final fails the release for it.
rm -f "$WORK/steps/"*
echo queued > "$WORK/steps/1.jobs"; : > "$WORK/steps/1.artifacts"
echo completed > "$WORK/steps/2.jobs"; echo host-pack-cuda-linux-aarch64 > "$WORK/steps/2.artifacts"
run watch
check "watch: packs alone are held to the end" grep -q 'not attached' "$WORK/watch.log"
if run final; then check "final: packs alone fail the release" false; else check "final: packs alone fail the release" true; fi

[ "$fail" -eq 0 ] || { echo "--- logs"; cat "$WORK"/*.log; exit 1; }
echo "all release publishing checks passed"
