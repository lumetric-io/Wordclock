#!/usr/bin/env bash
# Checks that an OTA tree is fit for the signed host, https://ota.chronolett.com.
#
#   tools/check_ota_signatures.sh [<tree>]      default: dist/ota-signed-stage
#
# Fails unless:
#   - every artifacts/*/manifest.json and fs.json carries a signature by a key
#     in src/ota_pubkeys.h,
#   - every URL in the tree is on the signed host,
#   - every manifest names the product whose directory it sits in, and the
#     binary next to it has the size and SHA-256 the manifest states,
#   - every channel points at manifests that pass the above when they are in
#     this tree. (A staging tree is not a full mirror: a manifest that is
#     already on the host and not staged again is reported, not failed.)
#
# These are the checks a clock makes, done before anything is sent.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TREE="${1:-$REPO/dist/ota-signed-stage}"
BASE="https://ota.chronolett.com"
[[ -d "$TREE" ]] || { echo "check_ota_signatures: no such tree: $TREE" >&2; exit 1; }

FAILS=0
fail() { echo "  FAIL  $1"; FAILS=$((FAILS + 1)); }
count=0

while IFS= read -r -d '' m; do
  count=$((count + 1))
  rel="${m#"$TREE"/}"
  product="${rel%%/*}"
  if ! "$REPO/tools/sign-artifact.sh" --verify "$m" >/dev/null 2>&1; then
    fail "$rel: no valid signature"
    continue
  fi
  if ! out="$(python3 - "$m" "$product" "$BASE" <<'PY'
import hashlib, json, os, sys
path, product, base = sys.argv[1:4]
doc = json.load(open(path, encoding="utf-8"))
problems = []
if doc.get("product") != product:
    problems.append(f"product is {doc.get('product')!r}, directory is {product!r}")
url = doc.get("url", "")
if not url.startswith(base + "/" + product + "/"):
    problems.append(f"url not on the signed host for this product: {url}")
is_fs = os.path.basename(path) == "fs.json"
if is_fs and doc.get("fs") != "littlefs":
    problems.append("fs manifest without fs=littlefs")
if not is_fs and "fs" in doc:
    problems.append("firmware manifest carries an fs field")
binary = os.path.join(os.path.dirname(path), os.path.basename(url))
if os.path.isfile(binary):
    data = open(binary, "rb").read()
    if len(data) != doc.get("filesize"):
        problems.append(f"filesize {doc.get('filesize')} but binary is {len(data)}")
    if hashlib.sha256(data).hexdigest() != doc.get("sha256"):
        problems.append("sha256 does not match the binary")
else:
    problems.append(f"binary missing next to the manifest: {os.path.basename(url)}")
print("; ".join(problems))
sys.exit(1 if problems else 0)
PY
  )"; then
    fail "$rel: $out"
    continue
  fi
  echo "  ok    $rel"
done < <(find "$TREE" -path '*/artifacts/*' \( -name manifest.json -o -name fs.json \) -print0 | sort -z)

while IFS= read -r -d '' c; do
  rel="${c#"$TREE"/}"
  product="${rel%%/*}"
  while read -r url; do
    [[ -n "$url" ]] || continue
    if [[ "$url" != "$BASE/"* ]]; then
      fail "$rel: points off the signed host: $url"
      continue
    fi
    local_path="$TREE/${url#"$BASE"/}"
    if [[ ! -f "$local_path" ]]; then
      echo "  note  $rel: $(basename "$(dirname "$local_path")")/$(basename "$local_path") is not in this tree (must already be on the host)"
    elif ! "$REPO/tools/sign-artifact.sh" --verify "$local_path" >/dev/null 2>&1; then
      fail "$rel: points at a manifest without a valid signature: $url"
    fi
  done < <(python3 - "$c" <<'PY'
import json, sys
t = (json.load(open(sys.argv[1], encoding="utf-8")).get("target") or {})
for k in ("manifest_url", "fs_manifest_url"):
    if t.get(k):
        print(t[k])
PY
  )
done < <(find "$TREE" -path '*/channels/*.json' -print0 | sort -z)

# Nothing unsigned-looking may ride along.
if grep -rIl --include='*.json' 'ota2\.chronolett\.com' "$TREE" >/dev/null 2>&1; then
  fail "tree contains references to ota2.chronolett.com"
fi

echo
if [[ $FAILS -gt 0 ]]; then
  echo "$FAILS problem(s) in $TREE"
  exit 1
fi
echo "ok: $count manifest(s) in $TREE are signed and consistent"
