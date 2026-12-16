#!/usr/bin/env bash
# Whether main's Actions cache holds every GPU module a release of the commit checked out needs.
# A module that is not cached is built by the release itself: the release still comes out whole,
# hours later (the CUDA module for Windows takes three to four). Run it before tagging a release
# that moved llama.cpp, and wait for gpu-modules.yml on main if it says so; release-host.yml runs it
# too, so the run says at its top what it will wait for.
#
#   bash scripts/gpu-cache-check.sh [owner/repo]
#
# The modules are the packs' (packaging/packs.json): one per pack and target. Exits 1 if one is
# missing; needs `gh` signed in with read access to the repository's Actions.
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
REPO="${1:-${GITHUB_REPOSITORY:-$(gh repo view --json nameWithOwner --jq .nameWithOwner)}}"
missing=0
while read -r kind target; do
    key="$(bash scripts/gpu-module-key.sh "$kind" "$target")"
    found="$(gh api "repos/$REPO/actions/caches?ref=refs/heads/main&key=$key" \
        --jq "[.actions_caches[] | select(.key == \"$key\")] | length")"
    if [ "$found" -gt 0 ]; then
        echo "cached:  $kind $target"
    else
        missing=1
        echo "missing: $kind $target ($key)"
        if [ "${GITHUB_ACTIONS:-}" = true ]; then
            echo "::warning title=GPU module not cached::the $kind module for $target is built by this run, hours later than the rest; main's gpu-modules run caches it for the next release"
        fi
    fi
done < <(python3 -c '
import json, sys
for p in json.load(open("packaging/packs.json"))["packs"]:
    for t in p["targets"]:
        print(p["id"], t)')
exit "$missing"
