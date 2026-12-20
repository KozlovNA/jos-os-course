"""Boot a disposable data disk, then check that only the requested bytes changed."""

from pathlib import Path
import subprocess
import sys
import tempfile


def boot(args, expected, marker, address=None):
    """Запускает JOS и проверяет код выхода QEMU и сообщения ядра."""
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
        if address and f"PCI NVMe {address} IRQ=" not in log:
            raise SystemExit(f"Expected NVMe at {address}")
        if marker not in log or any(s in log for s in ("UBSAN:", "ASAN:", "kernel panic", "kernel warning")):
            raise SystemExit("Missing result or kernel diagnostics in serial log")
    # isa-debug-exit encodes the value written to port 0xf4.
    if result.returncode != ((expected << 1) | 1):
        raise SystemExit(f"Unexpected QEMU exit status {result.returncode}")


def check_disk(args, size, address="00:04.0", bus=None, nsid=None):
    """Создаёт временный диск и сравнивает весь образ с ожидаемым после записи."""
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "test.raw"
        expected = bytearray(16 * 1024 * 1024)
        expected[:13] = b"JOS-NVME-TEST"
        expected[16 * size:29 * size] = b"\xa5" * (13 * size)
        path.write_bytes(expected)
        slot = address.split(":")[1]
        location = f"bus={bus},addr={slot}" if bus else f"addr={slot}"
        device = (f"nvme,{location},serial=JOS0001,drive=scratch,"
                  f"logical_block_size={size},physical_block_size={size}")
        devices = ["-device", device]
        if nsid:
            devices = ["-device", f"nvme,{location},serial=JOS0001,id=ctrl",
                       "-device", f"nvme-ns,bus=ctrl,drive=scratch,nsid={nsid},"
                                  f"logical_block_size={size},physical_block_size={size}"]
        boot(args + ["-drive", f"file={path},if=none,format=raw,id=scratch"] + devices,
             1, "NVMe guest tests passed", address)
        expected[17 * size:28 * size] = bytes((i * 37 + i // size) % 256 for i in range(11 * size))
        expected[-size:] = b"\x5a" * size
        if path.read_bytes() != expected:
            raise SystemExit("Data disk differs from the expected image")
        print(f"NVMe host image check passed ({size}-byte sectors)", flush=True)


if __name__ == "__main__":
    args = sys.argv[1:]
    check_disk(args, 512)
    if "-S" not in args:
        check_disk(args, 512, nsid=7)
        check_disk(args, 4096, "00:05.0")
        # Функция 0 занята, функция 1 отсутствует. Поиск должен дойти до функции 2.
        check_disk(args + ["-device", "pci-testdev,addr=05.0,multifunction=on"], 512, "00:05.2")
        # Прошивка назначает шине за первым корневым портом номер 1.
        check_disk(args + ["-device", "pcie-root-port,id=rp1,slot=6,addr=06.0"],
                   512, "01:00.0", bus="rp1")
        boot(args, 2, "NVMe no data disk")
        print("NVMe boot without data disk passed")
