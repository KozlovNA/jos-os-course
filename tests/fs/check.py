#!/usr/bin/env python3
"""Run the JOSFS monitor or lab6 checks in disposable build trees.

From the repo root, with the local EFI loaders and OVMF firmware available:
    python3 tests/fs/check.py monitor
    python3 tests/fs/check.py lab6

Both checks use the working tree. Lab6 needs a local GDB socket. A timeout
or triple fault fails the boot check even when the allocator scores 100/100.
"""

import argparse
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
BOOT = {"X64": "BOOTX64.efi", "IA32": "BOOTIa32.efi"}

# Match output lines, excluding the monitor's echo of the input command.
COMMANDS = [
    ("help", r"fs - JOSFS commands .*"),
    ("fs info", r"JOSFS v1 test RAM disk, 96 KiB, unmounted"),
    ("fs mount ram", r"fs mount failed \(-3\).*"),
    ("fs mkfs", r"fs mkfs failed \(-3\).*"),
    ("fs mkfs ram", r"fs mkfs OK"),
    ("fs mount ram", r"fs mount OK"),
    ("fs mkdir /docs", r"fs mkdir OK"),
    ("fs mkdir /docs/sub", r"fs mkdir OK"),
    ("fs touch /docs/sub/hello", r"fs touch OK"),
    ("fs write /docs/sub/hello hello from JOS", r"fs write OK"),
    ("fs touch /docs/sub/hello", r"fs touch OK"),
    ("fs ls", r"dir docs  inode=\d+ bytes=64"),
    ("fs ls /docs/sub", r"file hello  inode=\d+ bytes=14"),
    ("fs stat /docs/sub/hello", r"file /docs/sub/hello  inode=\d+ bytes=14"),
    ("fs cat /docs/sub/hello", r"hello from JOS"),
    ("fs rmdir /docs", r"fs rmdir failed \(-13\).*"),
    ("fs mkfs ram", r"fs mkfs failed \(-13\).*"),
    ("fs write /docs/sub/hello again", r"fs write OK"),
    ("fs sync", r"fs sync OK"),
    ("fs umount", r"fs umount OK"),
    ("fs mount ram", r"fs mount OK"),
    ("fs cat /docs/sub/hello", r"again"),
    ("fs stat /docs/sub/hello", r"file /docs/sub/hello  inode=\d+ bytes=5"),
    ("fs rm /docs/sub/hello", r"fs rm OK"),
    ("fs rmdir /docs/sub", r"fs rmdir OK"),
    ("fs rmdir /docs", r"fs rmdir OK"),
    ("fs stat /docs", r"fs stat failed \(-10\).*"),
    ("fs umount", r"fs umount OK"),
]


def copy_tree(tree, arch):
    # Avoid make clean, boot-volume writes and hook changes in the checkout.
    files = subprocess.check_output(["git", "ls-files", "-z"], cwd=ROOT)
    paths = {ROOT / os.fsdecode(name) for name in files.split(b"\0") if name}
    paths.update((ROOT / "kern/fs").glob("*.[ch]"))
    for src in paths:
        dst = tree / src.relative_to(ROOT)
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(src, dst)
    (tree / ".git/hooks").mkdir(parents=True)
    binaries = Path("LoaderPkg/Binaries")
    (tree / binaries).mkdir(parents=True, exist_ok=True)
    for name in (f"OVMF-{arch}.fd", f"Loader-{arch}.efi"):
        shutil.copy(ROOT / binaries / name, tree / binaries / name)


def read_prompt(guest):
    deadline = time.monotonic() + 30
    output = bytearray()
    while not output.endswith(b"K> "):
        delay = deadline - time.monotonic()
        if delay <= 0 or not select.select([guest.stdout], [], [], delay)[0]:
            raise RuntimeError("timeout waiting for the JOS prompt")
        chunk = os.read(guest.stdout.fileno(), 4096)
        if not chunk:
            raise RuntimeError("QEMU stopped before the JOS prompt")
        sys.stdout.buffer.write(chunk)
        sys.stdout.buffer.flush()
        output.extend(chunk)
    text = output.decode(errors="replace").replace("\r", "")
    if any(error in text for error in ("kernel panic", "UBSAN:", "KASAN:")):
        raise RuntimeError("kernel or sanitizer diagnostic")
    return text.splitlines()


def run_monitor(tree, arch):
    cmd = [
        os.environ.get("QEMU", "qemu-system-x86_64"),
        "-display", "none", "-serial", "stdio", "-no-reboot",
        "-M", "q35", "-m", "512M", "-cpu", "Nehalem",
        "-bios", f"LoaderPkg/Binaries/OVMF-{arch}.fd",
        "-drive", "format=raw,file=fat:LoaderPkg/ESP,snapshot=on",
    ]
    with subprocess.Popen(cmd, cwd=tree, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, env=dict(os.environ, TMPDIR=str(tree))) as guest:
        try:
            if "RAM disk tests passed" not in read_prompt(guest):
                raise RuntimeError("RAM disk test completion missing")
            for command, expected in COMMANDS:
                guest.stdin.write((command + "\r").encode())
                guest.stdin.flush()
                lines = [line for line in read_prompt(guest) if line != command]
                if not any(re.fullmatch(expected, line) for line in lines):
                    raise RuntimeError(f"unexpected response to {command!r}")
        finally:
            guest.terminate()
            try:
                guest.wait(timeout=3)
            except subprocess.TimeoutExpired:
                guest.kill()


def check_lab6(tree, arch):
    env = dict(os.environ, TMPDIR=str(tree), OFFLINE_MODE="1", ARCHS=arch)
    grade = subprocess.run(["./grade-lab6"], cwd=tree, env=env, text=True,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(grade.stdout, flush=True)
    log = (tree / "qemu.log").read_text(errors="replace")
    problems = []
    if grade.returncode or "Score: 100/100" not in grade.stdout:
        problems.append("allocator regression or grader failure")
    if "Timeout!" in grade.stdout:
        problems.append("monitor timeout")
    if "Triple fault" in log:
        problems.append("triple fault")
    if problems:
        fault = re.search(r"v=0d .*?pc=([\da-fA-F]+)", log)
        if fault:
            address = "0x" + fault[1]
            print(f"#GP at {address}", flush=True)
            subprocess.run(["addr2line", "-fe", "obj/kern/kernel", address], cwd=tree)
        raise RuntimeError(", ".join(problems))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("check", choices=["monitor", "lab6"])
    parser.add_argument("--arch", choices=BOOT)
    args = parser.parse_args()
    failed = False
    for arch in ([args.arch] if args.arch else BOOT):
        try:
            with tempfile.TemporaryDirectory(prefix="jos-fs-") as directory:
                tree = Path(directory)
                copy_tree(tree, arch)
                if args.check == "monitor":
                    subprocess.run(["make", "-j4", f"ARCHS={arch}", "RAMDISK_TEST=1",
                                    "EXTRA_CFLAGS=-DFS_MONITOR_DEMO",
                                    "LoaderPkg/ESP/EFI/BOOT/kernel",
                                    f"LoaderPkg/ESP/EFI/BOOT/{BOOT[arch]}"], cwd=tree, check=True)
                    run_monitor(tree, arch)
                else:
                    check_lab6(tree, arch)
            print(f"{arch} {args.check} PASS", flush=True)
        except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
            print(f"{arch} {args.check} FAIL ({error})", file=sys.stderr, flush=True)
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
