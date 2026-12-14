#!/usr/bin/env bash
# Put a flash kit into the staged OTA tree without cutting a release.
#
#   tools/publish-flash-kit.sh -p <product> -v <version>   # backfill a version
#   tools/publish-flash-kit.sh --selftest [--build]        # the flash self-test
#
# A release writes the kit by itself (publish-ota.sh). This script covers the
# two cases a release does not:
#
#   - a version that was published before the kit existed. The bootloader and
#     the partition table come from .pio/build/<product>/, so build that
#     product from the same platform first. They do not depend on the firmware
#     version, only on the platform and the partition csv.
#   - the flash self-test (tools/flash-selftest), which is not a product and
#     has no release. It lands in <tree>/flash-selftest/current/.
#
# It writes into the staging tree only. Ship it with tools/sync-ota.sh.
#
# Environment:
#   OTA_ROOT   staging tree (default: dist/ota-stage)

set -euo pipefail

PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OTA_ROOT="${OTA_ROOT:-$PROJECT_ROOT/dist/ota-stage}"

PRODUCT=""
VERSION=""
SELFTEST=false
BUILD=false
FORCE=false

die() { echo "❌ $*" >&2; exit 1; }

while [ $# -gt 0 ]; do
  case "$1" in
    -p|--product) PRODUCT="${2:?--product needs a value}"; shift 2 ;;
    -v|--version) VERSION="${2:?--version needs a value}"; shift 2 ;;
    --selftest)   SELFTEST=true; shift ;;
    --build)      BUILD=true; shift ;;
    --force)      FORCE=true; shift ;;
    -h|--help)    sed -n '2,21p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "unknown option: $1" ;;
  esac
done

[[ "$OTA_ROOT" != "/srv/ota" ]] || die "write to a staging tree and sync it, not to the live root"

PIO="${PIO:-$(command -v pio || echo "$HOME/.platformio/penv/bin/pio")}"

if [[ "$SELFTEST" == true ]]; then
  [[ -z "$PRODUCT$VERSION" ]] || die "--selftest takes no product or version"
  SRC="$PROJECT_ROOT/tools/flash-selftest"
  [[ "$BUILD" == true ]] && "$PIO" run -d "$SRC"
  python3 "$PROJECT_ROOT/tools/make_flash_kit.py" \
    --build-dir "$SRC/.pio/build/flash-selftest" \
    --out-dir "$OTA_ROOT/flash-selftest/current" \
    --product flash-selftest --version current --include-firmware
  exit 0
fi

[[ -n "$PRODUCT" && -n "$VERSION" ]] || die "give -p <product> and -v <version>, or --selftest"
[[ -d "$PROJECT_ROOT/products/$PRODUCT" ]] || die "unknown product: $PRODUCT"

ART_DIR="$OTA_ROOT/$PRODUCT/artifacts/$VERSION"
# A typo in the version would otherwise create a kit nothing points at.
if [[ ! -f "$ART_DIR/manifest.json" && "$FORCE" != true ]]; then
  die "no manifest.json in $ART_DIR. Seed staging first (tools/sync-ota.sh --seed --product $PRODUCT), or pass --force."
fi

[[ "$BUILD" == true ]] && "$PIO" run -e "$PRODUCT"

ARGS=(--build-dir "$PROJECT_ROOT/.pio/build/$PRODUCT" --out-dir "$ART_DIR"
      --product "$PRODUCT" --version "$VERSION"
      --check-header "$PROJECT_ROOT/src/language_nvs.h")
if [[ -f "$PROJECT_ROOT/products/$PRODUCT/product.json" ]]; then
  ARGS+=(--product-json "$PROJECT_ROOT/products/$PRODUCT/product.json")
fi
python3 "$PROJECT_ROOT/tools/make_flash_kit.py" "${ARGS[@]}"
