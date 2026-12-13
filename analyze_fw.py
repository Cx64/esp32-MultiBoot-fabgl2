#!/usr/bin/env python3
import json
import re
import struct
import sys
from pathlib import Path

# Limite definitivo per ota_0 su flash da 4MB (1920 KB)
MAX_OTA_SIZE = 0x1E0000  # 1,966,080 bytes

SPI_MODES = {0: "QIO", 1: "QOUT", 2: "DIO", 3: "DOUT", 4: "FAST_READ", 5: "SLOW_READ"}
FLASH_SIZES = {0: "1MB", 1: "2MB", 2: "4MB", 3: "8MB", 4: "16MB"}
CHIP_IDS = {0x0000: "ESP32", 0x0002: "ESP32-S2", 0x0005: "ESP32-C3", 0x0009: "ESP32-S3"}
DATA_SUBTYPES = {
    0x00: "ota", 0x01: "phy", 0x02: "nvs", 0x03: "coredump",
    0x04: "nvs_keys", 0x81: "fat", 0x82: "spiffs", 0x83: "littlefs",
}
STANDARD_DATA = {"nvs", "ota", "phy"}


def parse_app_header(data: bytes, offset: int = 0) -> dict | None:
    if len(data) < offset + 0x20 or data[offset] != 0xE9:
        return None

    _, _, spi_mode, speed_size, _ = struct.unpack_from("<BBBBI", data, offset)
    chip_id = struct.unpack_from("<H", data, offset + 12)[0]

    info = {
        "spi_mode": SPI_MODES.get(spi_mode, f"UNK({spi_mode})"),
        "flash_size": FLASH_SIZES.get((speed_size >> 4) & 0xF, "UNK"),
        "chip": CHIP_IDS.get(chip_id, f"0x{chip_id:04X}"),
        "project": "-",
        "version": "-",
        "idf_ver": "-",
    }

    desc_off = offset + 0x20
    if len(data) >= desc_off + 144:
        app_magic = struct.unpack_from("<I", data, desc_off)[0]
        if app_magic == 0xABCD5432:
            ver, proj, _, _, idf = struct.unpack_from("<32s32s16s16s32s", data, desc_off + 16)
            info["version"] = ver.split(b"\x00", 1)[0].decode(errors="ignore")
            info["project"] = proj.split(b"\x00", 1)[0].decode(errors="ignore")
            info["idf_ver"] = idf.split(b"\x00", 1)[0].decode(errors="ignore")

    return info


def parse_partition_table(data: bytes, offset: int = 0) -> list[dict]:
    parts = []
    pos = offset
    while pos + 32 <= len(data) and data[pos:pos + 2] == b"\xAA\x50":
        ptype, subtype, p_off, p_size, name, _ = struct.unpack_from("<BBII16sI", data, pos + 2)
        pname = name.split(b"\x00", 1)[0].decode(errors="ignore")
        stype_str = DATA_SUBTYPES.get(subtype, f"0x{subtype:02X}") if ptype == 1 else f"app(0x{subtype:02X})"
        parts.append({
            "name": pname,
            "type": "app" if ptype == 0 else "data",
            "subtype": stype_str,
            "offset": p_off,
            "size": p_size,
        })
        pos += 32
    return parts


def scan_fs_hints(data: bytes) -> list[str]:
    hints = []
    for pat, label in [
        (rb"/spiffs", "SPIFFS"),
        (rb"/littlefs", "LittleFS"),
        (rb"esp_vfs_fat_spiflash", "FAT-Flash"),
    ]:
        if re.search(pat, data):
            hints.append(label)
    return hints


def analyze_build_dir(build_dir: Path) -> dict | None:
    flasher_json = build_dir / "flasher_args.json"
    if not flasher_json.is_file():
        return None

    cfg = json.loads(flasher_json.read_text(encoding="utf-8"))
    flash_cfg = cfg.get("flash_settings", {})
    chip_cfg = cfg.get("extra_esptool_args", {}).get("chip", "unknown").upper()

    app_entry = cfg.get("app", {})
    pt_entry = cfg.get("partition-table", {})

    app_path = build_dir / app_entry.get("file", "")
    pt_path = build_dir / pt_entry.get("file", "")

    if not app_path.is_file():
        print(f"[ERR] {build_dir}: app binary non trovato ({app_path})")
        return None

    app_data = app_path.read_bytes()
    app_size = len(app_data)
    hdr = parse_app_header(app_data, 0)
    if not hdr:
        print(f"[ERR] {app_path}: header ESP32 (0xE9) non valido.")
        return None

    parts = parse_partition_table(pt_path.read_bytes(), 0) if pt_path.is_file() else []
    warnings = []

    flash_size = flash_cfg.get("flash_size", hdr["flash_size"]).upper()
    spi_mode = flash_cfg.get("flash_mode", hdr["spi_mode"]).upper()

    if hdr["chip"] != "ESP32" or (chip_cfg != "UNKNOWN" and chip_cfg != "ESP32"):
        warnings.append(f"Chip non compatibile: {hdr['chip']} / {chip_cfg}")
    if flash_size in ("8MB", "16MB"):
        warnings.append(f"Flash configurata a {flash_size} (> 4MB)")
    if spi_mode == "QIO":
        warnings.append("SPI mode QIO (verifica compatibilità su TTGO VGA32)")
    if app_size > MAX_OTA_SIZE:
        warnings.append(f"App ({app_size / 1024:.1f} KB) supera ota_0 ({MAX_OTA_SIZE / 1024:.0f} KB)")

    extra_parts = [
        f"{p['name']}({p['subtype']}, {p['size'] // 1024}KB)"
        for p in parts
        if p["type"] == "data" and p["subtype"] not in STANDARD_DATA
    ]
    if extra_parts:
        warnings.append(f"Partizioni dati extra richieste: {', '.join(extra_parts)}")
    else:
        hints = scan_fs_hints(app_data)
        if hints:
            warnings.append(f"Stringhe filesystem interno trovate nel binario: {', '.join(hints)}")

    print(f"=== {hdr['project']} ({app_path.name}) ===")
    print(f"  Build dir : {build_dir}")
    print(f"  App size  : {app_size / 1024:.1f} KB (0x{app_size:X}) | Offset originale: {app_entry.get('offset', '?')}")
    print(f"  Versione  : {hdr['version']} | ESP-IDF: {hdr['idf_ver']}")
    print(f"  Target    : {hdr['chip']} | Flash: {flash_size} | SPI: {spi_mode} @ {flash_cfg.get('flash_freq', '?')}")

    if parts:
        print("  Partizioni (da partition-table.bin):")
        for p in parts:
            print(f"    - {p['name']:<14} {p['type']:<4} {p['subtype']:<10} @ 0x{p['offset']:06X} ({p['size'] / 1024:.1f} KB)")

    if warnings:
        for w in warnings:
            print(f"  [!] {w}")
    else:
        print("  [OK] Nessuna criticità rilevata.")
    print()

    return {
        "name": hdr["project"] if hdr["project"] != "-" else app_path.stem,
        "size_kb": app_size / 1024,
        "flash": f"{flash_size}/{spi_mode}",
        "extra": ", ".join(extra_parts) if extra_parts else "-",
        "status": "WARN" if warnings else "OK",
    }


def discover_builds(paths: list[Path]) -> list[Path]:
    found = []
    seen = set()
    for p in paths:
        if (p / "flasher_args.json").is_file():
            resolved = p.resolve()
            if resolved not in seen:
                seen.add(resolved)
                found.append(p)
        elif p.is_dir():
            for fj in sorted(p.rglob("flasher_args.json")):
                # Ignora eventuali flasher_args dentro sottocartelle bootloader
                if "bootloader" in fj.parts:
                    continue
                bdir = fj.parent
                resolved = bdir.resolve()
                if resolved not in seen:
                    seen.add(resolved)
                    found.append(bdir)
    return found


def main():
    inputs = [Path(arg) for arg in sys.argv[1:]] or [Path(".")]
    builds = discover_builds(inputs)

    if not builds:
        print("Nessuna cartella build ESP-IDF (con flasher_args.json) trovata.")
        sys.exit(1)

    results = []
    for b in builds:
        res = analyze_build_dir(b)
        if res:
            results.append(res)

    if len(results) > 1:
        print("=== RIEPILOGO COMPARATIVO ===")
        print(f"{'PROGETTO':<22} {'APP (KB)':>9}  {'FLASH/SPI':<10} {'STATO':<6} {'PARTIZIONI EXTRA'}")
        print("-" * 75)
        for r in results:
            print(f"{r['name']:<22} {r['size_kb']:>9.1f}  {r['flash']:<10} {r['status']:<6} {r['extra']}")
        max_kb = max(r["size_kb"] for r in results)
        print(f"\nBinario più grande: {max_kb:.1f} KB (margine rispetto a ota_0: {MAX_OTA_SIZE / 1024 - max_kb:.1f} KB)")


if __name__ == "__main__":
    main()