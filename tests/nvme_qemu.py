"""Boot a disposable data disk, then check that only the requested bytes changed."""

from pathlib import Path
import subprocess
import sys
import tempfile


def boot(args, expected, marker):
    debug = "-S" in args
    if debug:
        print("Run make gdb-nvme in another terminal.", flush=True)
    try:
        result = subprocess.run(args, stdout=None if debug else subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=None if debug else 35)
    except subprocess.TimeoutExpired as exc:
        print((exc.stdout or b"").decode(errors="replace"))
        raise SystemExit("QEMU timed out")
    if not debug:
        log = result.stdout.decode(errors="replace")
        print(log)
        if marker not in log or any(s in log for s in ("UBSAN:", "ASAN:", "kernel panic", "kernel warning")):
            raise SystemExit("Missing result or kernel diagnostics in serial log")
    # isa-debug-exit encodes the value written to port 0xf4.
    if result.returncode != ((expected << 1) | 1):
        raise SystemExit(f"Unexpected QEMU exit status {result.returncode}")


def check_disk(args, size):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "test.raw"
        expected = bytearray(16 * 1024 * 1024)
        expected[:13] = b"JOS-NVME-TEST"
        expected[16 * size:29 * size] = b"\xa5" * (13 * size)
        path.write_bytes(expected)
        device = ("nvme,addr=04.0,serial=JOS0001,drive=scratch,"
                  f"logical_block_size={size},physical_block_size={size}")
        boot(args + ["-drive", f"file={path},if=none,format=raw,id=scratch",
                     "-device", device], 1, "NVMe guest tests passed")
        expected[17 * size:28 * size] = bytes((i * 37 + i // size) % 256 for i in range(11 * size))
        expected[-size:] = b"\x5a" * size
        if path.read_bytes() != expected:
            raise SystemExit("Data disk differs from the expected image")
        print(f"NVMe host image check passed ({size}-byte sectors)", flush=True)


if __name__ == "__main__":
    args = sys.argv[1:]
    check_disk(args, 512)
    if "-S" not in args:
        check_disk(args, 4096)
        boot(args, 2, "NVMe no data disk")
        print("NVMe boot without data disk passed")
