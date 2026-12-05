#!/usr/bin/env bash
# Publish one product to the signed update host, https://ota.chronolett.com.
#
#   tools/publish-signed.sh [--push] <publish-ota.sh arguments>
#   e.g. tools/publish-signed.sh --push -p nextgen-50x50 -c early
#
# Wraps the three steps so they cannot be done half or against the wrong tree:
#   1. publish-ota.sh into dist/ota-signed-stage, signing both manifests,
#   2. check_ota_signatures.sh over that tree,
#   3. with --push only: sync-ota.sh to /srv/ota-signed on the host.
# Without --push nothing leaves this machine. Build the product first
# (pio run -e <product> and -t buildfs); the firmware from before signed
# updates and the ota2 tree are not touched by any of this.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
STAGE="${OTA_SIGNED_STAGE:-$REPO/dist/ota-signed-stage}"
TARGET="${OTA_SIGNED_TARGET:-vps-ota:/srv/ota-signed/}"

PUSH=false
if [[ "${1:-}" == "--push" ]]; then PUSH=true; shift; fi
[[ $# -gt 0 ]] || { sed -n '2,13p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 1; }

mkdir -p "$STAGE"
# publish-ota.sh reads the channel JSON already live to keep an unchanged
# filesystem under its published version. Harmless when the host is empty.
OTA_STAGE="$STAGE" OTA_TARGET="$TARGET" "$REPO/tools/sync-ota.sh" --seed || true

OTA_ROOT="$STAGE" OTA_BASE_URL="https://ota.chronolett.com" "$REPO/tools/publish-ota.sh" "$@"
"$REPO/tools/check_ota_signatures.sh" "$STAGE"

if [[ "$PUSH" == true ]]; then
  OTA_STAGE="$STAGE" OTA_TARGET="$TARGET" "$REPO/tools/sync-ota.sh"
else
  echo
  echo "Staged in $STAGE, not pushed. Add --push as the first argument to send it."
fi
