#!/usr/bin/env bash
# Writes a release's feed over the files in ASSETS and signs it (docs/desktop-app.md, "The feed"):
#
#   scripts/release-feed.sh TAG REPO ASSETS OUT
#
# OUT gets feed.json, feed.json.sig and the install scripts, install.sh carrying the public key it
# checks the feed with. FEED_SIGNING_KEY is the private key (the PEM); PUBLISHING=true when the feed
# will be attached to a release. A feed that will be published is never left unsigned: without the
# key, or with a key whose public half is not the one the builds check with (server/feed_key.h), this
# fails. A dry run without the key writes the feed unsigned. Run by release-host.yml each time it
# attaches files, so the feed always names what the release carries.
set -euo pipefail
TAG="$1" REPO="$2" ASSETS="$3" OUT="$4"
mkdir -p "$OUT"
python3 scripts/make-feed.py --tag "$TAG" --repo "$REPO" --assets "$ASSETS" \
    --packs packaging/packs.json --out "$OUT/feed.json"
cat "$OUT/feed.json"
if [ -z "${FEED_SIGNING_KEY:-}" ]; then
    if [ "${PUBLISHING:-false}" != "true" ]; then
        echo "no FEED_SIGNING_KEY: this dry run's feed stays unsigned"
        exit 0
    fi
    echo "::error::FEED_SIGNING_KEY is not set: no release goes out with an unsigned feed (docs/desktop-app.md, Signing the feed)"
    exit 1
fi
umask 077
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
KEY="$TMP/feed-key.pem"
printf '%s\n' "$FEED_SIGNING_KEY" > "$KEY"
# The public half, as the builds carry it: base64 of the raw 32 bytes, the last 32 of DER.
PUB="$(openssl pkey -in "$KEY" -pubout -outform DER | tail -c 32 | base64 -w0)"
WANT="$(sed -n 's/^inline constexpr const char \* kFeedPublicKey = "\([A-Za-z0-9+/=]*\)";$/\1/p' server/feed_key.h)"
if [ "$PUB" != "$WANT" ]; then
    echo "::error::the signing key's public half ($PUB) is not the one in server/feed_key.h ('$WANT'): no build could read this feed"
    exit 1
fi
openssl pkeyutl -sign -inkey "$KEY" -rawin -in "$OUT/feed.json" -out "$TMP/feed.sig"
openssl pkey -in "$KEY" -pubout -out "$TMP/feed-pub.pem"
openssl pkeyutl -verify -pubin -inkey "$TMP/feed-pub.pem" -rawin -in "$OUT/feed.json" -sigfile "$TMP/feed.sig"
base64 -w0 "$TMP/feed.sig" > "$OUT/feed.json.sig"
sed "s|@FEED_PUBLIC_KEY@|$PUB|" scripts/install.sh > "$OUT/install.sh"
cp scripts/install.ps1 "$OUT/install.ps1"
ls -l "$OUT"
