#!/usr/bin/env python3
"""Exercise JOSFS with the Q35 NVMe driver on disposable media only."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

from check import BOOT, ROOT, copy_firmware, copy_tree, run_monitor

# Until the branches are integrated, use the reviewed local Git object.
DRIVER = "2e533caa0a9ca8a41371da18d742fa1acb830544"
SIZE = 16 * 1024 * 1024
WELCOME = "Welcome to the JOS kernel monitor!"


def insert_before(path, anchor, text):
    source = path.read_text()
    if source.count(anchor) != 1:
        raise RuntimeError(f"unexpected integration point in {path}")
    path.write_text(source.replace(anchor, text + anchor))


def prepare(tree, arch):
    if (ROOT / "kern/nvme.c").exists():
        # After integration exercise the actual working tree without overlays.
        copy_tree(tree, arch)
        return
    archive = subprocess.check_output(["git", "archive", DRIVER], cwd=ROOT)
    subprocess.run(["tar", "-xf", "-"], cwd=tree, input=archive, check=True)
    copy_firmware(tree, arch)
    for path in ("kern/block.h", "inc/error.h"):
        if (tree / path).read_bytes() != (ROOT / path).read_bytes():
            raise RuntimeError(f"driver contract differs in {path}")
    shutil.copytree(ROOT / "kern/fs", tree / "kern/fs")
    for path in ("kern/ramdisk.c", "kern/ramdisk.h"):
        shutil.copy(ROOT / path, tree / path)
    insert_before(tree / "kern/Makefrag", "# Only build files if they exist.",
                  "OBJDIRS += kern/fs\n"
                  "KERN_SRCFILES += kern/ramdisk.c $(filter-out %_test.c,$(wildcard kern/fs/*.c))\n")
    monitor = tree / "kern/monitor.c"
    insert_before(monitor, "#include <kern/monitor.h>", "#include <kern/fs/commands.h>\n")
    entry = next(line for line in (ROOT / "kern/monitor.c").read_text().splitlines()
                 if '"fs"' in line and "mon_fs" in line)
    insert_before(monitor, '        {"help",', entry + "\n")


def check_device(tree, arch, sector):
    image = tree / f"scratch-{sector}.raw"
    with image.open("xb") as disk:
        disk.truncate(SIZE)
    devices = [
        "-drive", f"file={image},if=none,format=raw,id=scratch",
        "-device", "nvme,addr=04.0,serial=JOS0001,drive=scratch,"
                   f"logical_block_size={sector},physical_block_size={sector}",
    ]
    info = f"NVMe, {SIZE // sector} sectors of {sector} bytes, "
    run_monitor(tree, arch, [
        ("fs info", info + "unmounted"),
        ("fs mount nvme", r"fs mount failed \(-3\).*"),
        ("fs touch /missing", r"fs touch failed \(-10\).*"),
        ("fs mkfs nvme", r"fs mkfs failed \(-3\).*"),
        ("fs mkfs ram", "fs mkfs OK"),
        ("fs mount ram", "fs mount OK"),
        ("fs mount nvme", r"fs mount failed \(-13\).*"),
        ("fs info", info + "unmounted"),
        ("fs umount", "fs umount OK"),
    ], boot_line=WELCOME, devices=devices)
    if image.read_bytes() != bytes(SIZE):
        raise RuntimeError("empty NVMe image changed on failed mount")
    print(f"{arch} NVMe {sector} empty volume PASS", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=BOOT)
    args = parser.parse_args()
    for arch in ([args.arch] if args.arch else BOOT):
        with tempfile.TemporaryDirectory(prefix="jos-fs-nvme-", dir="/tmp") as directory:
            tree = Path(directory)
            prepare(tree, arch)
            subprocess.run(["make", "-j4", f"ARCHS={arch}", "NVME_MONITOR=1",
                            "LoaderPkg/ESP/EFI/BOOT/kernel",
                            f"LoaderPkg/ESP/EFI/BOOT/{BOOT[arch]}"], cwd=tree, check=True)
            run_monitor(tree, arch, [
                ("fs info", "NVMe unavailable"),
                ("fs mount nvme", r"fs mount failed \(-10\).*"),
                ("fs touch /missing", r"fs touch failed \(-10\).*"),
            ], boot_line=WELCOME)
            print(f"{arch} no NVMe PASS", flush=True)
            for sector in (512, 4096):
                check_device(tree, arch, sector)


if __name__ == "__main__":
    main()
