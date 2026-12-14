#!/usr/bin/env python3
import argparse
import json
import re
import shutil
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
CATEGORY_ORDER = {
    "Emulators": 0,
    "Games": 1,
    "Music": 2,
    "InputOutput": 3,
    "Library": 4,
    "Apps": 5,
}
NOVGA_APPS = {
    "compositebaseexample": "CVBS",
    "mousestudio": "Serial",
    "btmousestudio": "Serial",
    "tfttest": "TFT",
}
NON_APP_BINS = {"bootloader.bin", "partition-table.bin", "ota_data_initial.bin"}
KNOWN_CATEGORIES = {
    "altair8800": "Emulators",
    "macemulator": "Emulators",
    "multitaskingcpm": "Emulators",
    "pcemulator": "Emulators",
    "vic20": "Emulators",
    "esp32-c64-fabgl2": "Emulators",
    "classicracer": "Games",
    "elmuro": "Games",
    "freedoom": "Games",
    "spaceinvaders": "Games",
    "ansiterminal": "InputOutput",
    "filebrowser": "InputOutput",
    "networkterminal": "InputOutput",
    "drummachine": "Music",
    "songs": "Music",
    "soundchipsimulator": "Music",
    "synth": "Music",
    "audio": "Library",
    "btkeyboardscancodes": "Library",
    "btmousestudio": "Library",
    "collisiondetection": "Library",
    "compositebaseexample": "Library",
    "directvga": "Library",
    "doublebuffer": "Library",
    "graphicaluserinterface": "Library",
    "hardwaretest": "Library",
    "inputbox": "Library",
    "keyboardscancodes": "Library",
    "keyboardvirtualkeys": "Library",
    "loopbackterminal": "Library",
    "modelinestudio": "Library",
    "mouseonscreen": "Library",
    "mousestudio": "Library",
    "simpleterminalout": "Library",
    "simpletextterminalout": "Library",
    "sprites": "Library",
    "terminalcharset": "Library",
    "tfttest": "Library",
}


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


def infer_category(build_dir: Path | None, project: str) -> str:
    if build_dir is not None:
        resolved_parts = build_dir.resolve().parts
        prefix_map = [
            ("Emulators", "Emulators"),
            ("Games", "Games"),
            ("InputOutput", "InputOutput"),
            ("LibraryFeatures", "Library"),
            ("Music", "Music"),
        ]
        for part in resolved_parts:
            for prefix, category in prefix_map:
                if part == prefix or part.startswith(f"{prefix}_"):
                    return category

    low = project.lower()
    if low in KNOWN_CATEGORIES:
        return KNOWN_CATEGORIES[low]
    if "c64" in low or "emu" in low:
        return "Emulators"
    return "Apps"


def format_description(name: str, size_kb: float, idf_ver: str, filename: str, has_spiffs: bool) -> str:
    spiffs_note = " [SPIFFS]" if has_spiffs else ""
    novga_kind = NOVGA_APPS.get(name.lower()) or NOVGA_APPS.get(Path(filename).stem.lower())
    novga_note = f" [NOVGA: {novga_kind}]" if novga_kind else ""
    return f"{name} ({size_kb:.1f} KB, IDF {idf_ver}){spiffs_note}{novga_note}"


def make_unique_id(name: str, used: set[str]) -> str:
    slug = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-") or "firmware"
    slug = slug[:31].rstrip("-") or "firmware"
    candidate = slug
    idx = 2
    while candidate in used:
        suffix = f"-{idx}"
        candidate = f"{slug[:31 - len(suffix)].rstrip('-')}{suffix}"
        idx += 1
    used.add(candidate)
    return candidate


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
    exclude_reasons = []

    flash_size = flash_cfg.get("flash_size", hdr["flash_size"]).upper()
    spi_mode = flash_cfg.get("flash_mode", hdr["spi_mode"]).upper()

    if hdr["chip"] != "ESP32" or (chip_cfg != "UNKNOWN" and chip_cfg != "ESP32"):
        msg = f"Chip non compatibile: {hdr['chip']} / {chip_cfg}"
        warnings.append(msg)
        exclude_reasons.append(msg)
    if flash_size in ("8MB", "16MB"):
        msg = f"Flash configurata a {flash_size} (> 4MB)"
        warnings.append(msg)
        exclude_reasons.append(msg)
    if spi_mode == "QIO":
        warnings.append("SPI mode QIO (verifica compatibilità su TTGO VGA32)")
    if app_size <= 0 or app_size > MAX_OTA_SIZE:
        msg = f"App ({app_size / 1024:.1f} KB) supera ota_0 ({MAX_OTA_SIZE / 1024:.0f} KB)"
        warnings.append(msg)
        exclude_reasons.append(msg)
    if hdr["project"] == "esp32-MultiBoot-fabgl2":
        exclude_reasons.append("Launcher esp32-MultiBoot-fabgl2 escluso dall'export")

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

    name = hdr["project"] if hdr["project"] != "-" else app_path.stem
    return {
        "name": name,
        "size_kb": app_size / 1024,
        "flash": f"{flash_size}/{spi_mode}",
        "extra": ", ".join(extra_parts) if extra_parts else "-",
        "status": "WARN" if warnings else "OK",
        "app_path": app_path,
        "filename": app_path.name,
        "project": hdr["project"],
        "version": hdr["version"],
        "idf_ver": hdr["idf_ver"],
        "chip": hdr["chip"],
        "flash_size": flash_size,
        "spi_mode": spi_mode,
        "app_size": app_size,
        "extra_parts": extra_parts,
        "build_dir": build_dir,
        "compatible": len(exclude_reasons) == 0,
        "exclude_reason": "; ".join(exclude_reasons) if exclude_reasons else None,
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


def export_to_sd(results: list[dict], dest_dir: Path, timeout_sec: int) -> None:
    fw_dir = dest_dir / "firmware"
    fw_dir.mkdir(parents=True, exist_ok=True)
    clamped_timeout = max(0, min(60, timeout_sec))

    seen_files = set()
    eligible = []
    skipped = []

    for r in results:
        if not r["compatible"]:
            skipped.append((r["filename"], r["exclude_reason"] or "non compatibile"))
            continue
        if r["filename"] in seen_files:
            skipped.append((r["filename"], "nome file duplicato"))
            continue
        seen_files.add(r["filename"])
        cat = infer_category(r["build_dir"], r["name"])
        eligible.append((cat, r))

    eligible.sort(key=lambda item: (CATEGORY_ORDER.get(item[0], 99), item[1]["name"].lower(), item[1]["filename"].lower()))

    used_ids: set[str] = set()
    entries = []
    for cat, r in eligible:
        shutil.copy2(r["app_path"], fw_dir / r["filename"])
        has_spiffs = any("spiffs" in ep.lower() for ep in r["extra_parts"])
        desc = format_description(r["name"], r["size_kb"], r["idf_ver"], r["filename"], has_spiffs)
        entries.append({
            "id": make_unique_id(r["name"], used_ids),
            "name": r["name"],
            "category": cat,
            "file": r["filename"],
            "version": r["version"] if r["version"] != "-" else "",
            "description": desc,
        })

    menu_path = fw_dir / "menu.json"
    menu_payload = {
        "default_timeout_sec": clamped_timeout,
        "entries": entries,
    }
    menu_path.write_text(json.dumps(menu_payload, indent=2, ensure_ascii=True) + "\n", encoding="utf-8")

    print("=== EXPORT SD COMPLETATO ===")
    print(f"  Destinazione : {fw_dir.resolve()}")
    print(f"  menu.json    : {menu_path.resolve()} (timeout={clamped_timeout}s)")
    print(f"  Esportati    : {len(entries)} firmware")
    if skipped:
        print(f"  Esclusi      : {len(skipped)}")
        for fname, reason in skipped:
            print(f"    - {fname}: {reason}")


def reindex_sd(sd_dir: Path, timeout_sec: int) -> None:
    fw_dir = sd_dir / "firmware" if (sd_dir / "firmware").is_dir() else sd_dir
    if not fw_dir.is_dir():
        print(f"[ERR] Cartella firmware non trovata in {sd_dir}")
        sys.exit(1)

    clamped_timeout = max(0, min(60, timeout_sec))
    menu_path = fw_dir / "menu.json"
    existing_meta_by_file: dict[str, tuple[str | None, bool]] = {}
    if menu_path.is_file():
        try:
            old_menu = json.loads(menu_path.read_text(encoding="utf-8"))
            for item in old_menu.get("entries", []):
                fname = item.get("file", "")
                if fname:
                    cat = item.get("category") or None
                    had_spiffs = "[spiffs]" in str(item.get("description", "")).lower()
                    existing_meta_by_file[fname.lower()] = (cat, had_spiffs)
        except Exception:
            pass

    eligible = []
    skipped = []
    for bin_path in sorted(fw_dir.glob("*.bin")):
        fname = bin_path.name
        if fname.lower() in NON_APP_BINS:
            skipped.append((fname, "binario di sistema escluso"))
            continue
        data = bin_path.read_bytes()
        app_size = len(data)
        if app_size <= 0 or app_size > MAX_OTA_SIZE:
            skipped.append((fname, f"App ({app_size / 1024:.1f} KB) supera ota_0 ({MAX_OTA_SIZE / 1024:.0f} KB)"))
            continue
        hdr = parse_app_header(data, 0)
        if not hdr or hdr["project"] == "-":
            skipped.append((fname, "header ESP32 / esp_app_desc_t non valido"))
            continue
        if hdr["chip"] != "ESP32":
            skipped.append((fname, f"Chip non compatibile: {hdr['chip']}"))
            continue
        if hdr["flash_size"] in ("8MB", "16MB"):
            skipped.append((fname, f"Flash configurata a {hdr['flash_size']} (> 4MB)"))
            continue
        if hdr["project"] == "esp32-MultiBoot-fabgl2":
            skipped.append((fname, "Launcher esp32-MultiBoot-fabgl2 escluso"))
            continue

        name = hdr["project"]
        prev_cat, prev_spiffs = existing_meta_by_file.get(fname.lower(), (None, False))
        cat = prev_cat or infer_category(None, name)
        has_spiffs = prev_spiffs or ("SPIFFS" in scan_fs_hints(data))
        eligible.append((cat, {
            "name": name,
            "filename": fname,
            "size_kb": app_size / 1024,
            "version": hdr["version"] if hdr["version"] != "-" else "",
            "idf_ver": hdr["idf_ver"],
            "has_spiffs": has_spiffs,
        }))

    eligible.sort(key=lambda item: (CATEGORY_ORDER.get(item[0], 99), item[1]["name"].lower(), item[1]["filename"].lower()))

    used_ids: set[str] = set()
    entries = []
    for cat, item in eligible:
        desc = format_description(item["name"], item["size_kb"], item["idf_ver"], item["filename"], item["has_spiffs"])
        entries.append({
            "id": make_unique_id(item["name"], used_ids),
            "name": item["name"],
            "category": cat,
            "file": item["filename"],
            "version": item["version"],
            "description": desc,
        })

    menu_payload = {
        "default_timeout_sec": clamped_timeout,
        "entries": entries,
    }
    menu_path.write_text(json.dumps(menu_payload, indent=2, ensure_ascii=True) + "\n", encoding="utf-8")

    print("=== REINDEX SD COMPLETATO ===")
    print(f"  Cartella     : {fw_dir.resolve()}")
    print(f"  menu.json    : {menu_path.resolve()} (timeout={clamped_timeout}s)")
    print(f"  Indicizzati  : {len(entries)} firmware")
    if skipped:
        print(f"  Esclusi      : {len(skipped)}")
        for fname, reason in skipped:
            print(f"    - {fname}: {reason}")


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Analizza build ESP-IDF e opzionalmente esporta /firmware + menu.json per esp32-MultiBoot-fabgl2."
    )
    parser.add_argument(
        "paths",
        nargs="*",
        default=["."],
        help="Cartelle build ESP-IDF o directory radice da scansionare (default: .)",
    )
    parser.add_argument(
        "--export-sd",
        type=Path,
        default=None,
        metavar="DEST",
        help="Esporta i binari compatibili e genera menu.json dentro DEST/firmware/",
    )
    parser.add_argument(
        "--reindex-sd",
        type=Path,
        default=None,
        metavar="SD_DIR",
        help="Rigenera menu.json direttamente dai .bin presenti in SD_DIR/firmware/ (o SD_DIR)",
    )
    parser.add_argument(
        "--timeout",
        type=int,
        default=20,
        help="Valore default_timeout_sec scritto in menu.json (default: 20, range: 0..60)",
    )
    return parser.parse_args()


def main():
    args = parse_args()
    if args.reindex_sd is not None:
        reindex_sd(args.reindex_sd, args.timeout)
        return

    inputs = [Path(arg) for arg in args.paths]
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

    if args.export_sd is not None:
        print()
        export_to_sd(results, args.export_sd, args.timeout)


if __name__ == "__main__":
    main()
