#!/usr/bin/env bash
# Exercises tools/sign-artifact.sh with throwaway keys in a temp directory, and
# checks its output against a second Ed25519 implementation (Python's
# cryptography, when installed) in the exact form the firmware reads it.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SIGN="$REPO/tools/sign-artifact.sh"
T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
FAILS=0
ok()   { echo "  ok    $1"; }
fail() { echo "  FAIL  $1"; FAILS=$((FAILS + 1)); }
expect_fail() { local what="$1"; shift; if "$@" >/dev/null 2>&1; then fail "$what"; else ok "$what"; fi; }
expect_ok()   { local what="$1"; shift; if "$@" >/dev/null 2>&1; then ok "$what"; else fail "$what"; fi; }
pub_hex() { openssl pkey -in "$1" -pubout -outform DER | tail -c 32 | od -An -tx1 | tr -d ' \n'; }

mkdir -m 700 "$T/keys" "$T/other"
for k in "$T/keys/active.key.pem" "$T/keys/backup.key.pem" "$T/other/active.key.pem"; do
  openssl genpkey -algorithm ed25519 -out "$k" 2>/dev/null
  chmod 600 "$k"
done
printf '#define OTA_PUBKEY_ACTIVE_HEX "%s"\n#define OTA_PUBKEY_BACKUP_HEX "%s"\n' \
  "$(pub_hex "$T/keys/active.key.pem")" "$(pub_hex "$T/keys/backup.key.pem")" > "$T/pubkeys.h"
export OTA_PUBKEYS_FILE="$T/pubkeys.h"
printf '{\n  "product": "nextgen-50x50",\n  "version": "nextgen-50x50-26.12.10"\n}\n' > "$T/manifest.json"

echo "==> sign-artifact"
export OTA_SIGNING_DIR="$T/keys"
expect_ok   "signs with the active key" "$SIGN" "$T/manifest.json"
expect_ok   "verifies what it signed" "$SIGN" --verify "$T/manifest.json"
[[ "$(wc -l < "$T/manifest.json.sig")" == 1 && "$(wc -c < "$T/manifest.json.sig")" == 89 ]] \
  && ok "signature file is one line of 88 base64 characters" || fail "signature file shape"

cp "$T/manifest.json" "$T/tampered.json"; cp "$T/manifest.json.sig" "$T/tampered.json.sig"
echo >> "$T/tampered.json"
expect_fail "refuses a manifest with one byte appended" "$SIGN" --verify "$T/tampered.json"

cp "$T/manifest.json" "$T/backup.json"
mv "$T/keys/active.key.pem" "$T/keys/active.saved"; cp "$T/keys/backup.key.pem" "$T/keys/active.key.pem"
expect_ok   "a signature by the backup key verifies too" "$SIGN" "$T/backup.json"
mv "$T/keys/active.saved" "$T/keys/active.key.pem"

cp "$T/manifest.json" "$T/stranger.json"
OTA_SIGNING_DIR="$T/other" expect_fail "refuses to leave a signature by an untrusted key" "$SIGN" "$T/stranger.json"
[[ ! -e "$T/stranger.json.sig" ]] && ok "and removes that signature" || fail "untrusted signature left behind"

chmod 644 "$T/keys/active.key.pem"
cp "$T/manifest.json" "$T/loose.json"
expect_fail "refuses a key that is not mode 600" "$SIGN" "$T/loose.json"
chmod 600 "$T/keys/active.key.pem"
expect_fail "refuses a missing manifest" "$SIGN" "$T/nope.json"
printf 'not base64 !!\n' > "$T/garbage.json.sig"; cp "$T/manifest.json" "$T/garbage.json"
expect_fail "refuses a signature file that is not a signature" "$SIGN" --verify "$T/garbage.json"

if python3 -c 'import cryptography' 2>/dev/null; then
  if python3 - "$T/manifest.json" "$(pub_hex "$T/keys/active.key.pem")" <<'PY'
import base64, sys
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
body = open(sys.argv[1], "rb").read()
sig = base64.b64decode(open(sys.argv[1] + ".sig").read().strip(), validate=True)
Ed25519PublicKey.from_public_bytes(bytes.fromhex(sys.argv[2])).verify(sig, body)
PY
  then ok "an independent Ed25519 implementation accepts the signature"
  else fail "an independent Ed25519 implementation rejects the signature"; fi
else
  echo "  skip  independent check (python3 cryptography not installed)"
fi

echo
if [[ $FAILS -eq 0 ]]; then echo "all passed"; else echo "$FAILS failed"; exit 1; fi
