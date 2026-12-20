#!/usr/bin/env python3
"""Exercise JOSFS with the Q35 NVMe driver on disposable media only."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from check import BOOT, copy_tree, run_monitor

SIZE = 16 * 1024 * 1024
WELCOME = "Welcome to the JOS kernel monitor!"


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

    # Форматируем только временный образ, затем завершаем первый сеанс записи.
    run_monitor(tree, arch, [
        ("fs mkfs nvme --erase", "fs mkfs OK"),
        ("fs mount nvme", "fs mount OK"),
        ("fs mkfs nvme --erase", r"fs mkfs failed \(-13\).*"),
        ("fs info", info + "mounted"),
        ("fs mkdir /docs", "fs mkdir OK"),
        ("fs touch /docs/hello", "fs touch OK"),
        ("fs write /docs/hello hello from JOS", "fs write OK"),
        ("fs sync", "fs sync OK"),
        ("fs umount", "fs umount OK"),
    ], boot_line=WELCOME, devices=devices)

    # Новый процесс QEMU не может получить данные из памяти предыдущего ядра.
    run_monitor(tree, arch, [
        ("fs mount nvme", "fs mount OK"),
        ("fs ls /docs", r"file hello  inode=\d+ bytes=14"),
        ("fs cat /docs/hello", "hello from JOS"),
        ("fs rm /docs/hello", "fs rm OK"),
        ("fs rmdir /docs", "fs rmdir OK"),
        ("fs umount", "fs umount OK"),
        ("fs mount nvme", "fs mount OK"),
        ("fs stat /docs", r"fs stat failed \(-10\).*"),
        ("fs umount", "fs umount OK"),
    ], boot_line=WELCOME, devices=devices)
    print(f"{arch} NVMe {sector} persistence PASS", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=BOOT)
    parser.add_argument("--kasan", action="store_true")
    args = parser.parse_args()
    flags = []
    if args.kasan:
        llvm = os.environ.get("LLVM_CONFIG", "llvm-config-18")
        bindir = subprocess.check_output([llvm, "--bindir"], text=True).strip()
        flags = ["JOSLLVM=1", f"CLANGPREFIX={bindir}/", "LD=ld", "KUBSAN=1", "NVME_KASAN=1"]
    for arch in ([args.arch] if args.arch else BOOT):
        with tempfile.TemporaryDirectory(prefix="jos-fs-nvme-", dir="/tmp") as directory:
            tree = Path(directory)
            copy_tree(tree, arch)
            subprocess.run(["make", "-j4", f"ARCHS={arch}", "NVME_MONITOR=1", *flags,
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
