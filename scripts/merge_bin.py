#!/usr/bin/env python3
"""Merge ESP32-S3 bootloader, partitions, boot_app0, firmware, and littlefs into one flashable .bin."""
import glob
import json
import os
import struct
import subprocess
import sys
from pathlib import Path


def find_esptool_py() -> Path:
    candidates = [
        Path.home() / ".platformio/packages/tool-esptoolpy/esptool.py",
    ]
    for p in candidates:
        if p.exists():
            return p
    found = glob.glob(str(Path.home() / ".platformio/packages/tool-esptoolpy*/esptool.py"))
    if found:
        return Path(found[0])
    raise FileNotFoundError("PlatformIO esptool.py not found in ~/.platformio/packages")


def main() -> None:
    if len(sys.argv) < 4:
        print("Usage: merge_bin.py <pio_env> <version> <dist_dir> [pio_exe]", file=sys.stderr)
        sys.exit(2)

    pio_env = sys.argv[1]
    version = sys.argv[2]
    dist_dir = Path(sys.argv[3])
    pio_exe = sys.argv[4] if len(sys.argv) > 4 else "pio"

    dist_dir.mkdir(parents=True, exist_ok=True)
    build_dir = Path("firmware/.pio/build") / pio_env
    esptool_py = find_esptool_py()

    # Query PlatformIO idedata for exact flash image paths and offsets
    raw = subprocess.check_output(
        [pio_exe, "run", "-d", "firmware", "-e", pio_env, "-t", "idedata"],
        text=True,
        stderr=subprocess.STDOUT,
    )
    ide = None
    for line in raw.splitlines():
        line = line.strip()
        if line.startswith("{") and '"extra"' in line:
            ide = json.loads(line)
            break

    flash_images = {}
    app_off_from_ide = 0x10000
    if ide and "extra" in ide:
        for item in ide["extra"].get("flash_images", []):
            flash_images[int(item["offset"], 16)] = Path(item["path"])
        if "application_offset" in ide["extra"]:
            app_off_from_ide = int(ide["extra"]["application_offset"], 16)

    bootloader = flash_images.get(0x0, build_dir / "bootloader.bin")
    partitions = flash_images.get(0x8000, build_dir / "partitions.bin")
    boot_app0 = flash_images.get(
        0xE000,
        Path.home() / ".platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin",
    )
    firmware = build_dir / "firmware.bin"
    littlefs = build_dir / "littlefs.bin"

    for p in (bootloader, partitions, boot_app0, firmware, littlefs):
        if not p.exists():
            raise FileNotFoundError(f"Required binary missing: {p}")

    # Parse exact partition offsets from partitions.bin
    part_bytes = partitions.read_bytes()
    otadata_off = 0xE000
    app0_off = app_off_from_ide
    littlefs_off = None

    for i in range(0, len(part_bytes), 32):
        entry = part_bytes[i : i + 32]
        if len(entry) < 32:
            break
        magic, ptype, subtype, offset, _size = struct.unpack("<HBBII", entry[:12])
        if magic != 0x50AA:
            break
        if ptype == 0x01 and subtype == 0x00:
            otadata_off = offset
        elif ptype == 0x00 and subtype in (0x00, 0x10) and app0_off == 0x10000:
            app0_off = offset
        elif ptype == 0x01 and subtype == 0x82:
            littlefs_off = offset

    if littlefs_off is None:
        raise RuntimeError("SPIFFS/LittleFS partition not found in partitions.bin")

    flash_mode = "dio"
    flash_freq = "80m"
    flash_size = "4MB" if pio_env == "lilygo_t3s3" else "8MB"
    flash_mb = 4 if flash_size == "4MB" else 8
    flash_limit = flash_mb * 1024 * 1024

    parts = [
        (0x0, bootloader),
        (0x8000, partitions),
        (otadata_off, boot_app0),
        (app0_off, firmware),
        (littlefs_off, littlefs),
    ]
    parts.sort(key=lambda item: item[0])

    print(f"[FLASH] env={pio_env}  flash_mode={flash_mode}  flash_freq={flash_freq}  flash_size={flash_size}")
    for idx, (off, path) in enumerate(parts):
        sz = path.stat().st_size
        end = off + sz
        print(f"        0x{off:06x}..0x{end:06x} ({sz:>8d} B) : {path.name}")
        if end > flash_limit:
            raise RuntimeError(f"Segment {path.name} exceeds {flash_size} flash limit (end=0x{end:x})")
        if idx + 1 < len(parts):
            next_off, next_path = parts[idx + 1]
            if end > next_off:
                raise RuntimeError(
                    f"Segment overlap: {path.name} (0x{off:x}..0x{end:x}) overlaps {next_path.name} (0x{next_off:x})"
                )

    out_bin = dist_dir / f"carinthiamesh-observer-{pio_env}-{version}.bin"
    cmd = [
        sys.executable,
        str(esptool_py),
        "--chip", "esp32s3",
        "merge_bin",
        "--flash_mode", flash_mode,
        "--flash_freq", flash_freq,
        "--flash_size", flash_size,
        "-o", str(out_bin),
    ]
    for off, path in parts:
        cmd.extend([hex(off), str(path)])

    subprocess.run(cmd, check=True)
    size_mb = out_bin.stat().st_size / (1024 * 1024)
    print(f"[OK] {out_bin} ({out_bin.stat().st_size} Bytes / {size_mb:.2f} MB)")


if __name__ == "__main__":
    main()
