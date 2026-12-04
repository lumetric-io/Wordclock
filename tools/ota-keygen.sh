#!/usr/bin/env bash
# ota-keygen.sh - generate the two Ed25519 key pairs that sign OTA manifests.
#
# Two pairs, on purpose:
#   active  signs every release. Its private half stays on the machine that
#           runs release.sh, outside any repository, mode 600.
#   backup  exists so a lost or leaked active key does not strand the fleet:
#           its PUBLIC half is compiled into the firmware from day one, its
#           PRIVATE half goes offline and is never used until that day.
#
# The private keys never go to the OTA host. A compromised OTA server must not
# be able to produce a valid update.
#
# Usage:
#   tools/ota-keygen.sh            generate into $OTA_SIGNING_DIR
#   tools/ota-keygen.sh --check    verify an existing directory, sign nothing new
#
# OTA_SIGNING_DIR defaults to ~/.config/chronolett-ota-signing.
#
# Run this yourself, once. It refuses to overwrite existing keys.
set -euo pipefail

DIR="${OTA_SIGNING_DIR:-$HOME/.config/chronolett-ota-signing}"
MODE="${1:-generate}"

die() { echo "ota-keygen: $*" >&2; exit 1; }

command -v openssl >/dev/null || die "openssl not found"
openssl list -public-key-algorithms 2>/dev/null | grep -qi ed25519 \
  || die "this openssl has no Ed25519 support"

# A key inside a git work tree is one 'git add -A' away from being published.
refuse_inside_repo() {
  local probe="$1"
  while [[ ! -d "$probe" ]]; do probe="$(dirname "$probe")"; done
  if git -C "$probe" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    die "$1 is inside a git repository; choose a directory outside every repo"
  fi
}

# Raw 32-byte public key as lowercase hex. The DER SubjectPublicKeyInfo of an
# Ed25519 key is a fixed 12-byte prefix followed by the 32 key bytes.
pub_hex() {
  openssl pkey -in "$1" -pubout -outform DER | tail -c 32 | od -An -tx1 | tr -d ' \n'
}

# Sign and verify a throwaway message, so a key that cannot sign is found now
# and not on release day.
roundtrip() {
  local key="$1" tmp
  tmp="$(mktemp -d)"
  printf 'ota-keygen self-test %s\n' "$(date -u +%FT%TZ)" > "$tmp/msg"
  openssl pkey -in "$key" -pubout -out "$tmp/pub.pem"
  openssl pkeyutl -sign -inkey "$key" -rawin -in "$tmp/msg" -out "$tmp/sig"
  [[ "$(stat -c %s "$tmp/sig")" == 64 ]] || { rm -rf "$tmp"; die "$key: signature is not 64 bytes"; }
  openssl pkeyutl -verify -pubin -inkey "$tmp/pub.pem" -rawin -in "$tmp/msg" \
    -sigfile "$tmp/sig" >/dev/null || { rm -rf "$tmp"; die "$key: self-test verify failed"; }
  rm -rf "$tmp"
}

write_pubkeys() {
  {
    echo "# OTA manifest signing keys, public halves. Safe to commit."
    echo "# Generated $(date -u +%F) by tools/ota-keygen.sh"
    for name in active backup; do
      [[ -f "$DIR/$name.key.pem" ]] && echo "$name $(pub_hex "$DIR/$name.key.pem")"
    done
  } > "$DIR/pubkeys.txt"
  chmod 644 "$DIR/pubkeys.txt"
}

refuse_inside_repo "$DIR"

case "$MODE" in
  generate)
    for name in active backup; do
      [[ -e "$DIR/$name.key.pem" ]] && die "$DIR/$name.key.pem already exists; refusing to overwrite"
    done
    [[ -e "$DIR/pubkeys.txt" ]] && die "$DIR/pubkeys.txt already exists; refusing to overwrite"
    umask 077
    mkdir -p "$DIR"
    chmod 700 "$DIR"
    for name in active backup; do
      openssl genpkey -algorithm ed25519 -out "$DIR/$name.key.pem"
      chmod 600 "$DIR/$name.key.pem"
      roundtrip "$DIR/$name.key.pem"
    done
    write_pubkeys
    cat <<EOF

Keys written to $DIR

  active.key.pem   stays here, mode 600
  backup.key.pem   MOVE THIS OFFLINE NOW, then delete it from this machine
  pubkeys.txt      the public halves, for src/ota_pubkeys.h

Public keys:
$(grep -v '^#' "$DIR/pubkeys.txt" | sed 's/^/  /')

Next:
  1. Store backup.key.pem in the password manager (and on paper if you like).
  2. Read it back from there and compare:  sha256sum $DIR/backup.key.pem
  3. Only then:  shred -u $DIR/backup.key.pem
  4. Tell the other partner where the backup lives.
  5. tools/ota-keygen.sh --check
EOF
    ;;
  --check)
    [[ -f "$DIR/active.key.pem" ]] || die "no active key in $DIR"
    [[ -f "$DIR/pubkeys.txt" ]] || die "no pubkeys.txt in $DIR"
    perm="$(stat -c %a "$DIR/active.key.pem")"
    [[ "$perm" == 600 ]] || die "active.key.pem is mode $perm, expected 600"
    perm="$(stat -c %a "$DIR")"
    [[ "$perm" == 700 ]] || die "$DIR is mode $perm, expected 700"
    roundtrip "$DIR/active.key.pem"
    recorded="$(awk '$1=="active"{print $2}' "$DIR/pubkeys.txt")"
    [[ "$recorded" == "$(pub_hex "$DIR/active.key.pem")" ]] \
      || die "active.key.pem does not match the public key recorded in pubkeys.txt"
    [[ -n "$(awk '$1=="backup"{print $2}' "$DIR/pubkeys.txt")" ]] \
      || die "pubkeys.txt has no backup public key"
    if [[ -f "$DIR/backup.key.pem" ]]; then
      echo "WARNING: backup.key.pem is still on this machine. Move it offline, then shred it."
      exit 2
    fi
    echo "ok: active key signs and matches pubkeys.txt, backup private key is not on this machine"
    ;;
  *)
    die "unknown argument '$MODE' (use no argument, or --check)"
    ;;
esac
