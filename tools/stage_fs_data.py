"""Build each filesystem image from a staged copy of data/, minus what the
product does not serve.

data/ is one directory shared by every env, and PlatformIO packs all of it.
That put bootstrap.html - the factory product picker, served only by the
nextgen-bootstrap firmware - into every product's fs.bin. Harmless on the
device, but not for releases: publish-ota.sh decides whether a clock needs a
filesystem update by hashing the image contents, and a filesystem update
rewrites the whole LittleFS partition, log files included. So every edit to
the factory tool forced a log-wiping filesystem update on the entire fleet,
for a file no clock ever opens.

This pre-script points PROJECT_DATA_DIR at <build dir>/fs_data, a fresh copy
of data/ without the files listed below. The bootstrap env is left alone: its
image keeps the full directory, exactly as before.

release.sh strips console statements from data/ itself, before it runs
buildfs, so the staged copy picks those edits up unchanged.
"""

import os
import shutil

from SCons.Script import COMMAND_LINE_TARGETS, Import

Import("env")

BOOTSTRAP_ENV = "nextgen-bootstrap"

# Paths relative to data/ that only the bootstrap firmware serves.
BOOTSTRAP_ONLY = {"bootstrap.html"}

FS_TARGETS = {"buildfs", "uploadfs", "uploadfsota", "upload_all"}


def stage(env):
    pio_env = env.get("PIOENV")
    if not pio_env or pio_env == BOOTSTRAP_ENV:
        return
    # Only product envs carry a product.json; this keeps the native test envs
    # and anything ad hoc on the plain data/ directory.
    project_dir = env["PROJECT_DIR"]
    if not os.path.isfile(os.path.join(project_dir, "products", pio_env, "product.json")):
        return

    source = os.path.join(project_dir, "data")
    staged = os.path.join(env.subst("$BUILD_DIR"), "fs_data")

    # Redirect unconditionally so every target sees the same directory, but
    # only pay for the copy when a filesystem image is actually being built.
    env.Replace(PROJECT_DATA_DIR=staged, PROJECTDATA_DIR=staged)
    if not FS_TARGETS.intersection(COMMAND_LINE_TARGETS):
        return

    # Rebuilt from scratch every time: a file deleted from data/ must not
    # survive in the image because an earlier build staged it.
    shutil.rmtree(staged, ignore_errors=True)
    skipped = []

    def ignore(directory, names):
        rel_dir = os.path.relpath(directory, source)
        dropped = []
        for name in names:
            rel = name if rel_dir == "." else os.path.join(rel_dir, name).replace(os.sep, "/")
            if rel in BOOTSTRAP_ONLY:
                dropped.append(name)
                skipped.append(rel)
        return dropped

    shutil.copytree(source, staged, ignore=ignore)
    print(f"stage_fs_data: {pio_env}: staged data/ -> {staged}")
    print(f"stage_fs_data: left out {sorted(skipped) if skipped else 'nothing'}")


stage(env)
