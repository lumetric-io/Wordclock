#!/usr/bin/env bash
# Sign an update manifest, or check a signature.
#
#   tools/sign-artifact.sh <manifest.json>            writes <manifest.json>.sig
#   tools/sign-artifact.sh --verify <manifest.json>   exit 0 only if a trusted key signed it
#
# The signature is Ed25519 over the exact bytes of the file, stored as one line
# of base64. Change one byte of the manifest afterwards, a trailing newline
# included, and it no longer verifies: sign last.
#
# Signing reads the private key from $OTA_SIGNING_DIR/active.key.pem (default
# ~/.config/chronolett-ota-signing, as made by tools/ota-keygen.sh). Verifying
# needs no private key: the trusted public keys come from src/ota_pubkeys.h,
# the same file the firmware is built from, or from $OTA_PUBKEYS_FILE.
set -euo pipefail

die() { echo "sign-artifact: $*" >&2; exit 1; }

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIR="${OTA_SIGNING_DIR:-$HOME/.config/chronolett-ota-signing}"
PUBKEYS_FILE="${OTA_PUBKEYS_FILE:-$REPO/src/ota_pubkeys.h}"

# Every 64-character hex string in the file is a trusted public key.
trusted_keys() {
  [[ -f "$PUBKEYS_FILE" ]] || die "no public keys at $PUBKEYS_FILE"
  grep -oE '\b[0-9a-f]{64}\b' "$PUBKEYS_FILE" || die "no public keys found in $PUBKEYS_FILE"
}

# Raw 32-byte key (hex) to a PEM that openssl accepts: the DER of an Ed25519
# public key is a fixed 12-byte prefix followed by the key.
pub_pem() {
  printf '302A300506032B6570032100%s' "$1" | basenc -d --base16 \
    | openssl pkey -pubin -inform DER -out "$2"
}

verify() {
  local file="$1" sigfile="$1.sig" tmp key ok=1
  [[ -f "$file" ]] || die "$file does not exist"
  [[ -f "$sigfile" ]] || die "$sigfile does not exist"
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' RETURN
  base64 -d "$sigfile" > "$tmp/sig" 2>/dev/null || die "$sigfile is not base64"
  [[ "$(stat -c %s "$tmp/sig")" == 64 ]] || die "$sigfile does not hold a 64-byte signature"
  while read -r key; do
    pub_pem "${key^^}" "$tmp/pub.pem"
    if openssl pkeyutl -verify -pubin -inkey "$tmp/pub.pem" -rawin -in "$file" \
         -sigfile "$tmp/sig" >/dev/null 2>&1; then
      ok=0
      break
    fi
  done < <(trusted_keys)
  return $ok
}

case "${1:-}" in
  --verify)
    [[ $# -eq 2 ]] || die "usage: sign-artifact.sh --verify <manifest.json>"
    if verify "$2"; then
      echo "ok: $2 is signed by a trusted key"
    else
      die "$2: signature does NOT match any trusted key"
    fi
    ;;
  ""|-*)
    die "usage: sign-artifact.sh [--verify] <manifest.json>"
    ;;
  *)
    [[ $# -eq 1 ]] || die "usage: sign-artifact.sh <manifest.json>"
    FILE="$1"
    KEY="$DIR/active.key.pem"
    [[ -f "$FILE" ]] || die "$FILE does not exist"
    [[ -f "$KEY" ]] || die "no signing key at $KEY (tools/ota-keygen.sh makes one)"
    [[ "$(stat -c %a "$KEY")" == 600 ]] || die "$KEY is not mode 600; refusing to use it"
    if git -C "$(dirname "$KEY")" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
      die "$KEY sits inside a git repository; refusing to use it"
    fi
    TMP="$(mktemp -d)"
    trap 'rm -rf "$TMP"' EXIT
    openssl pkeyutl -sign -inkey "$KEY" -rawin -in "$FILE" -out "$TMP/sig"
    [[ "$(stat -c %s "$TMP/sig")" == 64 ]] || die "signature is not 64 bytes"
    base64 -w0 "$TMP/sig" > "$TMP/sig.b64"
    echo >> "$TMP/sig.b64"
    # Write next to the manifest only once it is complete, then prove it with
    # the public keys the clocks carry: a signature made with a key the
    # firmware does not trust must fail here and not in the field.
    cp "$TMP/sig.b64" "$FILE.sig"
    if ! verify "$FILE"; then
      rm -f "$FILE.sig"
      die "signed $FILE, but the result does not verify against $PUBKEYS_FILE; signature removed"
    fi
    echo "signed: $FILE.sig"
    ;;
esac
