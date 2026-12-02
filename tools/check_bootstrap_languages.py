"""Fail the bootstrap build when its language table and the products disagree.

Bootstrap writes the language of the mounted front plate to NVS before it
installs a product (src/bootstrap_provision.cpp). Which languages it offers per
product is a hand-written column in kBootstrapProducts; which languages a
product can actually speak is the `grids` list in products/<id>/product.json.
Nothing else ties the two together, and both ways of drifting are silent:

  * a language in the table but not in the build is written to NVS and then
    ignored - the clock renders its build default on the wrong plate;
  * a language in the build but not in the table can never be chosen in the
    factory, so that plate ships on the build default.

A grid's language is the part of its name before the first underscore
(`de_50x50_v1` -> `de`), the convention every file in src/grid_variants follows.

Runs as a PlatformIO pre-script in the nextgen-bootstrap env, and standalone:
    python3 tools/check_bootstrap_languages.py
"""

import json
import os
import re
import sys

ROW = re.compile(r'\{\s*"(nextgen-[^"]+)"\s*,[^{}]*\{([^{}]*)\}\s*\}')


def table_languages(source_path):
    with open(source_path, "r", encoding="utf-8") as handle:
        text = handle.read()
    start = text.index("kBootstrapProducts[] = {")
    end = text.index("};", start)
    table = {}
    for product_id, langs in ROW.findall(text[start:end]):
        table[product_id] = re.findall(r'"([^"]+)"', langs)
    return table


def product_languages(product_json):
    with open(product_json, "r", encoding="utf-8") as handle:
        grids = json.load(handle).get("grids") or []
    langs = []
    for grid in grids:
        lang = grid.split("_", 1)[0]
        if lang not in langs:
            langs.append(lang)
    return langs


def check(project_dir):
    table = table_languages(os.path.join(project_dir, "src", "bootstrap_provision.cpp"))
    errors = []
    if not table:
        errors.append("could not read any product row from kBootstrapProducts")
    for product_id, offered in sorted(table.items()):
        product_json = os.path.join(project_dir, "products", product_id, "product.json")
        if not os.path.isfile(product_json):
            errors.append(f"{product_id}: listed in kBootstrapProducts but has no product.json")
            continue
        built = product_languages(product_json)
        if not offered:
            errors.append(f"{product_id}: no languages listed in kBootstrapProducts")
        if sorted(offered) != sorted(built):
            errors.append(
                f"{product_id}: bootstrap offers {offered}, product.json builds {built}"
            )
    return errors


def main(project_dir):
    errors = check(project_dir)
    if errors:
        for error in errors:
            print(f"bootstrap_languages: ERROR: {error}", file=sys.stderr)
        sys.exit(1)
    print("bootstrap_languages: table matches every product.json")


try:
    from SCons.Script import Import  # type: ignore

    Import("env")
    main(env["PROJECT_DIR"])  # noqa: F821 - injected by PlatformIO
except ImportError:
    if __name__ == "__main__":
        main(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
