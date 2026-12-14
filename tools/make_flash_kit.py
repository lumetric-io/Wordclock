#!/usr/bin/env python3
"""Build the "flash kit" that the browser flasher needs next to an OTA artifact.

The OTA tree carries what a running clock pulls: firmware.bin and fs.bin. A
blank chip needs three things more, and this script puts them in the artifact
directory:

  bootloader.bin    second-stage bootloader, written at 0x0
  partitions.bin    partition table, written at 0x8000
  nvs-<lang>.bin    a ready-made NVS partition holding the factory language,
                    one per front plate the product ships with
  flash.json        offsets, sizes and sha256 of the above, plus where the
                    firmware, the filesystem and the NVS image go

Why the NVS image: until now the bootstrap firmware stored `lang` and
`lang_src=factory` (writeFactoryLanguage() in src/bootstrap_provision.cpp)
before it installed the product firmware. A chip that is flashed straight
from the browser never runs bootstrap, so the same two keys have to arrive as
bytes. Without them a German plate boots Dutch, because the build default is
the first variant for every clock. The key names and the namespace must stay
in step with src/language_nvs.h; `--check-header` fails when they drift.

The offsets are read from partitions.bin itself, not from the csv, so the
manifest describes the table that is really shipped.

Usage:
  tools/make_flash_kit.py --build-dir .pio/build/nextgen-50x50 \
      --product nextgen-50x50 --version nextgen-50x50-26.12.05 \
      --out-dir dist/ota-stage/nextgen-50x50/artifacts/nextgen-50x50-26.12.05

  # the flash self-test: no languages, firmware listed in the manifest
  tools/make_flash_kit.py --build-dir tools/flash-selftest/.pio/build/flash-selftest \
      --product flash-selftest --version current --include-firmware \
      --out-dir dist/ota-stage/flash-selftest/current

  # inspect an NVS partition read from a chip
  tools/make_flash_kit.py --parse-nvs nvs.bin
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import sys
import zlib

PAGE = 4096
ENTRY = 32
ENTRIES_PER_PAGE = 126
NVS_NAMESPACE = "wc_display"
KEY_LANG = "lang"
KEY_SOURCE = "lang_src"
SRC_FACTORY = "factory"

TYPE_U8 = 0x01
TYPE_STR = 0x21


def crc(data: bytes) -> int:
    # Same as crc32_le(0xFFFFFFFF, ...) in the ESP ROM, which is what nvs uses.
    return zlib.crc32(data, 0xFFFFFFFF) & 0xFFFFFFFF


def _entry(ns: int, typ: int, span: int, key: str, data8: bytes) -> bytes:
    k = key.encode("ascii")
    if len(k) > 15:
        raise ValueError(f"nvs key too long: {key}")
    head = bytes([ns, typ, span, 0xFF])
    body = k.ljust(16, b"\0") + data8
    return head + struct.pack("<I", crc(head + body)) + body


def _str_entries(ns: int, key: str, value: str) -> bytes:
    raw = value.encode("utf-8") + b"\0"
    padded = raw + b"\xff" * (-len(raw) % ENTRY)
    span = 1 + len(padded) // ENTRY
    data8 = struct.pack("<HHI", len(raw), 0xFFFF, crc(raw))
    return _entry(ns, TYPE_STR, span, key, data8) + padded


def build_nvs(lang: str, size: int) -> bytes:
    """One active page: namespace entry, lang, lang_src. Other pages blank."""
    if size % PAGE or size < 3 * PAGE:
        raise ValueError("nvs partition must be a multiple of 4096, at least 3 pages")
    ns = 1
    entries = _entry(0, TYPE_U8, 1, NVS_NAMESPACE, bytes([ns]) + b"\xff" * 7)
    entries += _str_entries(ns, KEY_LANG, lang)
    entries += _str_entries(ns, KEY_SOURCE, SRC_FACTORY)
    used = len(entries) // ENTRY
    assert used <= ENTRIES_PER_PAGE

    # Page header: state ACTIVE, sequence 0, format version 2 (0xFE).
    head = struct.pack("<II", 0xFFFFFFFE, 0) + b"\xfe" + b"\xff" * 19
    head += struct.pack("<I", crc(head[4:28]))
    # Two bits per entry, 0b11 empty, 0b10 written.
    bitmap = (1 << 256) - 1
    for i in range(used):
        bitmap &= ~(1 << (2 * i))
    page = head + bitmap.to_bytes(32, "little") + entries
    page += b"\xff" * (PAGE - len(page))
    return page + b"\xff" * (size - PAGE)


def parse_nvs(blob: bytes):
    """Yield (page, index, namespace index, type, key, value, crc_ok)."""
    for p in range(len(blob) // PAGE):
        page = blob[p * PAGE:(p + 1) * PAGE]
        state = struct.unpack("<I", page[:4])[0]
        if state == 0xFFFFFFFF:
            continue
        bitmap = int.from_bytes(page[32:64], "little")
        i = 0
        while i < ENTRIES_PER_PAGE:
            if (bitmap >> (2 * i)) & 3 != 2:
                i += 1
                continue
            e = page[64 + i * ENTRY:64 + (i + 1) * ENTRY]
            ns, typ, span = e[0], e[1], e[2]
            ok = struct.unpack("<I", e[4:8])[0] == crc(e[:4] + e[8:])
            key = e[8:24].split(b"\0")[0].decode("ascii", "replace")
            value = e[24:32]
            if typ == TYPE_STR:
                n, _, dcrc = struct.unpack("<HHI", e[24:32])
                raw = page[64 + (i + 1) * ENTRY:64 + (i + 1) * ENTRY + n]
                ok = ok and dcrc == crc(raw)
                value = raw.rstrip(b"\0")
            yield p, i, ns, typ, key, value, ok
            i += max(span, 1)


def read_partitions(blob: bytes):
    parts = []
    for off in range(0, len(blob), 32):
        e = blob[off:off + 32]
        if len(e) < 32 or e[:2] != b"\xaa\x50":
            break
        typ, sub, offset, size = struct.unpack("<BBII", e[2:12])
        name = e[12:28].split(b"\0")[0].decode("ascii")
        parts.append({"name": name, "type": typ, "subtype": sub,
                      "offset": offset, "size": size})
    return parts


def find_part(parts, typ, sub):
    for p in parts:
        if p["type"] == typ and p["subtype"] == sub:
            return p
    raise SystemExit(f"partition type {typ:#x}/{sub:#x} not in partitions.bin")


def languages_of(product_json: str):
    """A grid's language is the part of its name before the first underscore."""
    with open(product_json, encoding="utf-8") as f:
        grids = json.load(f).get("grids") or []
    out = []
    for g in grids:
        code = g.split("_", 1)[0]
        if not re.fullmatch(r"[a-z]{2,8}", code):
            raise SystemExit(f"cannot derive a language from grid '{g}'")
        if code not in out:
            out.append(code)
    return out


def check_header(path: str):
    text = open(path, encoding="utf-8").read()
    want = {"NS_DISPLAY": NVS_NAMESPACE, "KEY_LANG": KEY_LANG,
            "KEY_SOURCE": KEY_SOURCE, "SRC_FACTORY": SRC_FACTORY}
    bad = []
    for name, value in want.items():
        m = re.search(rf"\b{name}\b[^=;]*=\s*\"([^\"]*)\"", text)
        if not m or m.group(1) != value:
            bad.append(f"{name}: header has {m.group(1) if m else 'nothing'}, script has {value}")
    if bad:
        raise SystemExit("language_nvs.h and make_flash_kit.py disagree:\n  " + "\n  ".join(bad))


def describe(path: str, **extra):
    data = open(path, "rb").read()
    d = {"file": os.path.basename(path), "size": len(data),
         "sha256": hashlib.sha256(data).hexdigest()}
    d.update(extra)
    return d


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build-dir")
    ap.add_argument("--out-dir")
    ap.add_argument("--product")
    ap.add_argument("--version")
    ap.add_argument("--product-json", help="products/<id>/product.json; omit for no languages")
    ap.add_argument("--include-firmware", action="store_true",
                    help="also copy firmware.bin and list it (self-test kit)")
    ap.add_argument("--check-header", help="src/language_nvs.h to compare the key names with")
    ap.add_argument("--parse-nvs", help="print the entries of an NVS partition image and exit")
    a = ap.parse_args()

    if a.parse_nvs:
        blob = open(a.parse_nvs, "rb").read()
        names = {}
        for p, i, ns, typ, key, value, ok in parse_nvs(blob):
            if ns == 0:
                names[value[0]] = key
            shown = value.decode("utf-8", "replace") if typ == TYPE_STR else value.hex()
            print(f"page {p} entry {i:3} ns={names.get(ns, ns)!s:12} type={typ:#04x} "
                  f"{key:16} {shown} {'ok' if ok else 'CRC BAD'}")
        return

    for need in ("build_dir", "out_dir", "product", "version"):
        if not getattr(a, need):
            ap.error(f"--{need.replace('_', '-')} is required")
    if a.check_header:
        check_header(a.check_header)

    os.makedirs(a.out_dir, exist_ok=True)
    for name in ("bootloader.bin", "partitions.bin"):
        src = os.path.join(a.build_dir, name)
        if not os.path.isfile(src):
            raise SystemExit(f"missing {src}")
        shutil.copyfile(src, os.path.join(a.out_dir, name))
        os.chmod(os.path.join(a.out_dir, name), 0o644)

    parts = read_partitions(open(os.path.join(a.out_dir, "partitions.bin"), "rb").read())
    nvs = find_part(parts, 0x01, 0x02)
    app0 = find_part(parts, 0x00, 0x10)
    otadata = find_part(parts, 0x01, 0x00)
    fs = find_part(parts, 0x01, 0x82)

    doc = {
        "schema": 1,
        "product": a.product,
        "version": a.version,
        "chip": "esp32-s3",
        "flash_size": 16 * 1024 * 1024,
        "bootloader": describe(os.path.join(a.out_dir, "bootloader.bin"), offset=0x0),
        "partitions": describe(os.path.join(a.out_dir, "partitions.bin"), offset=0x8000),
        "firmware": {"offset": app0["offset"], "max_size": app0["size"]},
        "filesystem": {"offset": fs["offset"], "max_size": fs["size"]},
        "nvs": {"offset": nvs["offset"], "size": nvs["size"]},
        "otadata": {"offset": otadata["offset"], "size": otadata["size"]},
        "languages": [],
    }

    if a.include_firmware:
        src = os.path.join(a.build_dir, "firmware.bin")
        if not os.path.isfile(src):
            raise SystemExit(f"missing {src}")
        shutil.copyfile(src, os.path.join(a.out_dir, "firmware.bin"))
        os.chmod(os.path.join(a.out_dir, "firmware.bin"), 0o644)
        doc["firmware"].update(describe(os.path.join(a.out_dir, "firmware.bin")))
        if doc["firmware"]["size"] > app0["size"]:
            raise SystemExit("firmware.bin does not fit the app partition")

    if a.product_json:
        for lang in languages_of(a.product_json):
            name = f"nvs-{lang}.bin"
            path = os.path.join(a.out_dir, name)
            image = build_nvs(lang, nvs["size"])
            # Read it back the way the firmware would before it is published.
            got = {k: v.decode() for _, _, ns, t, k, v, ok in parse_nvs(image)
                   if ns == 1 and t == TYPE_STR and ok}
            if got != {KEY_LANG: lang, KEY_SOURCE: SRC_FACTORY}:
                raise SystemExit(f"generated nvs image for '{lang}' does not read back: {got}")
            with open(path, "wb") as f:
                f.write(image)
            os.chmod(path, 0o644)
            doc["languages"].append(describe(path, code=lang))

    out = os.path.join(a.out_dir, "flash.json")
    with open(out, "w", encoding="utf-8") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")
    os.chmod(out, 0o644)
    langs = ", ".join(l["code"] for l in doc["languages"]) or "none"
    print(f"  flash kit: {out} (languages: {langs})")


if __name__ == "__main__":
    main()
