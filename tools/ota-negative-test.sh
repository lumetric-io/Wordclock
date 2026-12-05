#!/usr/bin/env bash
# Offer a bench clock updates it has to refuse, on the signed update host.
#
#   tools/ota-negative-test.sh <case> [product]        product: nextgen-50x50
#
#   bad-signature  a newer version whose manifest is signed by a key the
#                  firmware does not trust. The binary is a good one, so a
#                  clock that wrongly accepts it comes to no harm.
#                  Expect: "manifest refused: signature not made by a trusted key"
#   bad-hash       a newer version with a valid signature, but a firmware.bin
#                  with one byte changed. Expect: "SHA-256 of the download does
#                  not match the signed manifest", and the clock keeps running
#                  what it ran. A clock that wrongly accepts this one boots a
#                  damaged image: have USB at hand.
#   downgrade      the channel pointed at the previous, validly signed version.
#                  Expect: "Firmware already latest", no install.
#   restore        put the channel back as it was and empty the test
#                  artifacts. Always finish with this.
#
# Only the develop channel is touched, which no clock in the field follows.
# This writes to the live host with rsync directly, around the check in
# sync-ota.sh, because a tree that check passes is exactly what is not wanted
# here. bad-hash signs a test manifest with the real key; restore removes it.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CASE="${1:-}"
PRODUCT="${2:-nextgen-50x50}"
CHANNEL="develop"
BASE="https://ota.chronolett.com"
TARGET="${OTA_SIGNED_TARGET:-vps-ota:/srv/ota-signed/}"
WORK="$REPO/dist/ota-negative/$PRODUCT"
SAVED="$WORK/channel.original.json"
UA="ESP32HTTPClient"

die() { echo "ota-negative-test: $*" >&2; exit 1; }
[[ -n "$CASE" ]] || { sed -n '2,24p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 1; }

mkdir -p "$WORK"
field() { python3 -c 'import json,sys; d=json.load(open(sys.argv[1])); 
for k in sys.argv[2:]: d=d[k]
print(d)' "$@"; }
fetch() { curl -fsS -m 120 -A "$UA" -H 'Cache-Control: no-cache' -o "$2" "$1"; }
push() { rsync -rt --checksum --chmod=D2775,F664 "$1" "${TARGET%/}/$2"; }

fetch "$BASE/$PRODUCT/channels/$CHANNEL.json" "$WORK/channel.live.json"
if [[ ! -f "$SAVED" ]]; then
  grep -q -- '-dev\.9[0-9][0-9]' "$WORK/channel.live.json" \
    && die "the live channel already points at a test version and no original is saved in $WORK"
  cp "$WORK/channel.live.json" "$SAVED"
  echo "saved the live channel file to $SAVED"
fi
ORIG_VERSION="$(field "$SAVED" target version)"
ORIG_MANIFEST_URL="$(field "$SAVED" target manifest_url)"
FS_MANIFEST_URL="$(field "$SAVED" target fs_manifest_url)"
[[ "$ORIG_VERSION" =~ -dev\.[0-9]+$ ]] || die "expected a -dev.N version on $CHANNEL, found $ORIG_VERSION"
STEM="${ORIG_VERSION%-dev.*}"

write_channel() {  # <version> <manifest_url>
  cat > "$WORK/$CHANNEL.json" <<EOF
{
  "schema": 1,
  "product": "$PRODUCT",
  "channel": "$CHANNEL",
  "target": {
  "version": "$1",
  "manifest_url": "$2",
  "fs_manifest_url": "$FS_MANIFEST_URL"
}
}
EOF
  push "$WORK/$CHANNEL.json" "$PRODUCT/channels/$CHANNEL.json"
}

# A test artifact: the firmware the channel really ships, under a newer version.
make_artifact() {  # <version>  -> leaves $ART with firmware.bin and manifest.json
  local version="$1"
  ART="$WORK/artifacts/$version"
  rm -rf "$ART"; mkdir -p "$ART"
  fetch "$ORIG_MANIFEST_URL" "$WORK/manifest.original.json"
  fetch "$(field "$WORK/manifest.original.json" url)" "$ART/firmware.bin"
  local size hash
  size="$(stat -c %s "$ART/firmware.bin")"
  hash="$(sha256sum "$ART/firmware.bin" | awk '{print $1}')"
  [[ "$hash" == "$(field "$WORK/manifest.original.json" sha256)" ]] || die "downloaded firmware does not match its manifest"
  cat > "$ART/manifest.json" <<EOF
{
  "schema": 1,
  "product": "$PRODUCT",
  "version": "$version",
  "chip": "esp32s3",
  "filesize": $size,
  "sha256": "$hash",
  "url": "$BASE/$PRODUCT/artifacts/$version/firmware.bin"
}
EOF
}

push_artifact() {  # <version>
  push "$ART/firmware.bin" "$PRODUCT/artifacts/$1/"
  push "$ART/manifest.json" "$PRODUCT/artifacts/$1/"
  push "$ART/manifest.json.sig" "$PRODUCT/artifacts/$1/"
  write_channel "$1" "$BASE/$PRODUCT/artifacts/$1/manifest.json"
}

case "$CASE" in
  bad-signature)
    V="$STEM-dev.900"
    make_artifact "$V"
    TMP="$(mktemp -d)"; trap 'rm -rf "$TMP"' EXIT
    openssl genpkey -algorithm ed25519 -out "$TMP/stranger.pem" 2>/dev/null
    openssl pkeyutl -sign -inkey "$TMP/stranger.pem" -rawin -in "$ART/manifest.json" -out "$TMP/sig"
    base64 -w0 "$TMP/sig" > "$ART/manifest.json.sig"; echo >> "$ART/manifest.json.sig"
    "$REPO/tools/sign-artifact.sh" --verify "$ART/manifest.json" >/dev/null 2>&1 \
      && die "the throwaway signature verifies against the trusted keys; something is badly wrong"
    push_artifact "$V"
    echo "live: $CHANNEL -> $V, signed by an untrusted key."
    echo "Check for update on the clock. Expect: manifest refused: signature not made by a trusted key"
    ;;
  bad-hash)
    V="$STEM-dev.901"
    make_artifact "$V"
    "$REPO/tools/sign-artifact.sh" "$ART/manifest.json" >/dev/null
    # One byte, in the middle, after signing: size and signature stay right.
    python3 - "$ART/firmware.bin" <<'PY'
import sys
p = sys.argv[1]
b = bytearray(open(p, "rb").read())
b[len(b) // 2] ^= 0xFF
open(p, "wb").write(b)
PY
    push_artifact "$V"
    echo "live: $CHANNEL -> $V, validly signed, firmware.bin damaged."
    echo "Check for update on the clock. Expect: SHA-256 of the download does not match the signed manifest"
    ;;
  downgrade)
    [[ "$ORIG_VERSION" =~ -dev\.([0-9]+)$ ]]
    N="${BASH_REMATCH[1]}"
    [[ "$N" -gt 1 ]] || die "no earlier -dev version to point at"
    V="$STEM-dev.$((N - 1))"
    fetch "$BASE/$PRODUCT/artifacts/$V/manifest.json" "$WORK/manifest.previous.json" \
      || die "$V is not on the host"
    write_channel "$V" "$BASE/$PRODUCT/artifacts/$V/manifest.json"
    echo "live: $CHANNEL -> $V (older, validly signed)."
    echo "Check for update on the clock. Expect: Firmware already latest, nothing installed"
    ;;
  restore)
    push "$SAVED" "$PRODUCT/channels/$CHANNEL.json"
    EMPTY="$(mktemp -d)"; trap 'rm -rf "$EMPTY"' EXIT
    for V in "$STEM-dev.900" "$STEM-dev.901"; do
      # Empties the directory on the host if it exists; the empty directory
      # itself stays and is harmless.
      rsync -r --delete "$EMPTY/" "${TARGET%/}/$PRODUCT/artifacts/$V/" 2>/dev/null || true
    done
    sleep 1
    fetch "$BASE/$PRODUCT/channels/$CHANNEL.json" "$WORK/channel.after.json"
    [[ "$(field "$WORK/channel.after.json" target version)" == "$ORIG_VERSION" ]] \
      || die "the host does not serve $ORIG_VERSION on $CHANNEL after the restore"
    for V in "$STEM-dev.900" "$STEM-dev.901"; do
      code="$(curl -s -o /dev/null -m 20 -A "$UA" -w '%{http_code}' "$BASE/$PRODUCT/artifacts/$V/manifest.json")"
      [[ "$code" == 404 ]] || die "$V/manifest.json still answers $code on the host"
    done
    rm -rf "$WORK"
    echo "restored: $CHANNEL -> $ORIG_VERSION, test artifacts removed from the host."
    ;;
  *)
    die "unknown case '$CASE'"
    ;;
esac
