#!/usr/bin/env bash
# Attaches a release-host run's files to its release as each build job hands them over, with a feed
# signed anew over all of them each time (docs/desktop-app.md, "The feed"):
#
#   scripts/release-publish.sh watch   # until every build job of the run is done
#   scripts/release-publish.sh final   # once, after them: everything the run has, again
#
# A build job's files are the workflow artifacts it keeps (host-<target>, host-pack-<pack>-<target>,
# ios-harness-sim); the GPU modules' own (gpu-*) are what the packs are made from, not release assets.
# `watch` puts the installers and archives out as soon as they are built, without waiting for a GPU
# module that takes hours; `final` catches what a re-run job made after `watch` ended, and fails a
# release left without its signed feed. UPLOAD=false (a dry run) attaches nothing and leaves the feed
# in ./out for the workflow to keep.
#
# Env: TAG, REPO (owner/name), RUN_ID, RUN_ATTEMPT, GH_TOKEN (contents: write, actions: read), UPLOAD,
# FEED_SIGNING_KEY. Runs from a checkout of the tag (scripts/release-feed.sh, scripts/make-feed.py).
set -euo pipefail
export LC_ALL=C # one order for ls and comm
MODE="$1"
ASSETS="$PWD/assets" OUT="$PWD/out" FETCHED="$PWD/fetched.txt"
mkdir -p "$ASSETS" "$OUT"
touch "$FETCHED"
export PUBLISHING="${UPLOAD:-false}"

# The run's build jobs that hand over release files, as "status" lines.
build_jobs() {
    gh api "repos/$REPO/actions/runs/$RUN_ID/attempts/$RUN_ATTEMPT/jobs" --paginate \
        --jq '.jobs[] | select((.name | startswith("cli (")) or (.name | startswith("packs (")) or .name == "ios-harness") | .status'
}

# Downloads the run's release artifacts not fetched yet; prints the files they brought.
fetch_new() {
    local before after name
    before="$(ls -1 "$ASSETS")"
    while read -r name; do
        [ -n "$name" ] || continue
        grep -qxF "$name" "$FETCHED" && continue
        gh run download "$RUN_ID" -R "$REPO" -n "$name" -D "$ASSETS" >&2
        echo "$name" >> "$FETCHED"
    done < <(gh api "repos/$REPO/actions/runs/$RUN_ID/artifacts" --paginate \
        --jq '.artifacts[] | select(.expired | not) | .name | select(startswith("host-") or startswith("ios-harness"))')
    after="$(ls -1 "$ASSETS")"
    comm -13 <(echo "$before") <(echo "$after")
}

# Signs a feed over everything fetched and attaches FILES with it: the feed and the install scripts
# only signed, and together.
attach() {
    local files=() f
    for f in "$@"; do files+=("$ASSETS/$f"); done
    bash scripts/release-feed.sh "$TAG" "$REPO" "$ASSETS" "$OUT"
    [ "$PUBLISHING" = true ] || return 0
    files+=("$OUT/feed.json" "$OUT/feed.json.sig" "$OUT/install.sh" "$OUT/install.ps1")
    ls -l "${files[@]}"
    gh release upload "$TAG" "${files[@]}" --clobber -R "$REPO"
}

case "$MODE" in
watch)
    while :; do
        # Read before fetching: a job seen done here has its artifact listed below.
        pending="$(build_jobs | grep -cv '^completed$' || true)"
        mapfile -t new < <(fetch_new)
        if [ ${#new[@]} -gt 0 ]; then attach "${new[@]}"; fi
        [ "$pending" -eq 0 ] && [ -n "$(build_jobs)" ] && break
        sleep 60
    done
    ;;
final)
    fetch_new > /dev/null
    mapfile -t all < <(ls -1 "$ASSETS")
    [ ${#all[@]} -gt 0 ] || { echo "::error::no archive to attach"; exit 1; }
    attach "${all[@]}"
    ;;
*)
    echo "usage: release-publish.sh watch|final" >&2
    exit 2
    ;;
esac
