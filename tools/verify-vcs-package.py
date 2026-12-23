#!/usr/bin/env python3
"""Verify the layout and PE architecture of the VCS x64 build package."""

from __future__ import annotations

import json
import struct
import sys
from pathlib import Path


MACHINE_AMD64 = 0x8664
MACHINE_I386 = 0x14C
PE32 = 0x10B
PE32_PLUS = 0x20B
IMAGE_FILE_DLL = 0x2000
FORBIDDEN_RUNTIME_DLLS = {
    "libgcc_s_seh-1.dll",
    "libstdc++-6.dll",
    "msvcp140.dll",
    "vcruntime140.dll",
    "ucrtbase.dll",
}


def require(condition: bool, message: str) -> None:
    if not condition:
        raise SystemExit(f"PACKAGE VERIFICATION FAILED: {message}")


def c_string(data: bytes, offset: int) -> str:
    require(0 <= offset < len(data), f"invalid string offset {offset:#x}")
    end = data.find(b"\0", offset)
    require(end >= 0, f"unterminated string at {offset:#x}")
    return data[offset:end].decode("ascii", errors="strict")


def parse_pe(path: Path) -> dict:
    data = path.read_bytes()
    require(len(data) >= 0x100 and data[:2] == b"MZ", f"{path.name} is not a PE file")
    pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
    require(data[pe_offset:pe_offset + 4] == b"PE\0\0", f"{path.name} has no PE signature")

    file_header = pe_offset + 4
    machine, section_count, timestamp, _, _, optional_size, characteristics = struct.unpack_from(
        "<HHIIIHH", data, file_header
    )
    optional = file_header + 20
    magic = struct.unpack_from("<H", data, optional)[0]
    directory_count_offset = optional + 108
    directory_count = struct.unpack_from("<I", data, directory_count_offset)[0]
    directories = [
        struct.unpack_from("<II", data, optional + 112 + index * 8)
        for index in range(min(directory_count, 16))
    ]

    sections = []
    section_offset = optional + optional_size
    for index in range(section_count):
        header = section_offset + index * 40
        name = data[header:header + 8].split(b"\0", 1)[0].decode("ascii", errors="replace")
        virtual_size, virtual_address, raw_size, raw_pointer = struct.unpack_from(
            "<IIII", data, header + 8
        )
        sections.append({
            "name": name,
            "virtual_size": virtual_size,
            "virtual_address": virtual_address,
            "raw_size": raw_size,
            "raw_pointer": raw_pointer,
        })

    def rva_to_offset(rva: int) -> int:
        for section in sections:
            start = section["virtual_address"]
            extent = max(section["virtual_size"], section["raw_size"])
            if start <= rva < start + extent:
                delta = rva - start
                require(delta < section["raw_size"], f"RVA {rva:#x} has no raw data")
                return section["raw_pointer"] + delta
        raise SystemExit(f"PACKAGE VERIFICATION FAILED: unmapped RVA {rva:#x} in {path.name}")

    imports = []
    if len(directories) > 1:
        import_rva, import_size = directories[1]
        if import_rva and import_size:
            descriptor = rva_to_offset(import_rva)
            for _ in range(import_size // 20):
                original_thunk, _, _, name_rva, first_thunk = struct.unpack_from(
                    "<IIIII", data, descriptor
                )
                descriptor += 20
                if not any((original_thunk, name_rva, first_thunk)):
                    break
                imports.append(c_string(data, rva_to_offset(name_rva)).lower())

    exports = []
    if directories and directories[0][0]:
        export_offset = rva_to_offset(directories[0][0])
        fields = struct.unpack_from("<IIHHIIIIIII", data, export_offset)
        number_of_names = fields[7]
        names_rva = fields[9]
        names_offset = rva_to_offset(names_rva)
        for index in range(number_of_names):
            name_rva = struct.unpack_from("<I", data, names_offset + index * 4)[0]
            exports.append(c_string(data, rva_to_offset(name_rva)))

    return {
        "path": str(path),
        "machine": machine,
        "optional_magic": magic,
        "characteristics": characteristics,
        "imports": sorted(set(imports)),
        "exports": sorted(exports),
    }


def main() -> None:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else "build/vcs-x64").resolve()
    game_root = root / "game-root"
    modloader_root = game_root / "modloader"
    readme_path = root / "README.txt"
    profiles_path = modloader_root / ".profiles"
    core_path = game_root / "modloader.asi"
    plugin_path = modloader_root / ".data" / "plugins" / "vcs" / "std.vcsfs.dll"
    module_plugin_path = modloader_root / ".data" / "plugins" / "vcs" / "std.vcsasi.dll"
    bridge_worker_path = modloader_root / ".data" / "plugins" / "vcs" / "vcs-x86-worker.exe"
    legacy_plugin_worker_path = modloader_root / ".data" / "plugins" / "vcs" / "vcs-legacy-plugin-worker.exe"
    config_templates = {
        "modloader.ini.0": modloader_root / ".data" / "modloader.ini.0",
        "config.ini.0": modloader_root / ".data" / "config.ini.0",
        "plugins.ini.0": modloader_root / ".data" / "plugins.ini.0",
    }

    require(game_root.is_dir(), f"missing installable game-root directory: {game_root}")
    require(modloader_root.is_dir(), f"missing {modloader_root}")
    require(profiles_path.is_dir(), f"missing profiles directory: {profiles_path}")
    require(readme_path.is_file(), f"missing English installation instructions: {readme_path}")
    readme_text = readme_path.read_text(encoding="utf-8")
    require("game-root" in readme_text and "CONTENTS" in readme_text,
            "README.txt must explain copying the contents of game-root into the game directory")
    require("vcs-legacy-plugin-worker.exe" in readme_text,
            "README.txt must list the original x86 Mod Loader plugin worker")
    require(core_path.is_file(), f"missing {core_path}")
    require(plugin_path.is_file(), f"missing {plugin_path}")
    require(module_plugin_path.is_file(), f"missing {module_plugin_path}")
    require(bridge_worker_path.is_file(), f"missing {bridge_worker_path}")
    require(legacy_plugin_worker_path.is_file(), f"missing {legacy_plugin_worker_path}")
    for name, path in config_templates.items():
        require(path.is_file() and path.stat().st_size > 0,
                f"missing or empty original Mod Loader config template: {path}")

    core = parse_pe(core_path)
    plugin = parse_pe(plugin_path)
    module_plugin = parse_pe(module_plugin_path)
    bridge_worker = parse_pe(bridge_worker_path)
    legacy_plugin_worker = parse_pe(legacy_plugin_worker_path)

    for name, pe in (
        ("modloader.asi", core),
        ("std.vcsfs.dll", plugin),
        ("std.vcsasi.dll", module_plugin),
    ):
        require(pe["machine"] == MACHINE_AMD64, f"{name} is not AMD64")
        require(pe["optional_magic"] == PE32_PLUS, f"{name} is not PE32+")
        require(pe["characteristics"] & IMAGE_FILE_DLL, f"{name} is not marked as a DLL")

    require(bridge_worker["machine"] == MACHINE_I386,
            "vcs-x86-worker.exe is not a 32-bit x86 executable")
    require(bridge_worker["optional_magic"] == PE32,
            "vcs-x86-worker.exe is not PE32")
    require(not (bridge_worker["characteristics"] & IMAGE_FILE_DLL),
            "vcs-x86-worker.exe is incorrectly marked as a DLL")

    forbidden_worker = FORBIDDEN_RUNTIME_DLLS.intersection(bridge_worker["imports"])
    require(not forbidden_worker,
            f"vcs-x86-worker.exe depends on an external C/C++ runtime: {sorted(forbidden_worker)}")

    require(legacy_plugin_worker["machine"] == MACHINE_I386,
            "vcs-legacy-plugin-worker.exe is not a 32-bit x86 executable")
    require(legacy_plugin_worker["optional_magic"] == PE32,
            "vcs-legacy-plugin-worker.exe is not PE32")
    require(not (legacy_plugin_worker["characteristics"] & IMAGE_FILE_DLL),
            "vcs-legacy-plugin-worker.exe is incorrectly marked as a DLL")
    forbidden_legacy_worker = FORBIDDEN_RUNTIME_DLLS.intersection(legacy_plugin_worker["imports"])
    require(not forbidden_legacy_worker,
            "vcs-legacy-plugin-worker.exe depends on an external C/C++ runtime: "
            f"{sorted(forbidden_legacy_worker)}")

    required_exports = {"GetLoaderVersion", "GetPluginData"}
    require(required_exports.issubset(set(plugin["exports"])),
            "std.vcsfs.dll is missing original Mod Loader plugin exports")

    require(required_exports.issubset(set(module_plugin["exports"])),
            "std.vcsasi.dll is missing original Mod Loader plugin exports")

    forbidden = FORBIDDEN_RUNTIME_DLLS.intersection(
        set(plugin["imports"]) | set(module_plugin["imports"])
    )
    require(not forbidden, f"a VCS plugin depends on an external C++ runtime: {sorted(forbidden)}")

    result = {
        "status": "ok",
        "architecture": "AMD64 / PE32+",
        "core": {"file": "modloader.asi", "imports": core["imports"]},
        "x86_bridge_worker": {
            "file": "modloader/.data/plugins/vcs/vcs-x86-worker.exe",
            "machine": bridge_worker["machine"],
            "optional_magic": bridge_worker["optional_magic"],
            "imports": bridge_worker["imports"],
        },
        "legacy_x86_plugin_worker": {
            "file": "modloader/.data/plugins/vcs/vcs-legacy-plugin-worker.exe",
            "machine": legacy_plugin_worker["machine"],
            "optional_magic": legacy_plugin_worker["optional_magic"],
            "imports": legacy_plugin_worker["imports"],
        },
        "plugins": [
            {
                "file": "modloader/.data/plugins/vcs/std.vcsfs.dll",
                "exports": plugin["exports"],
                "imports": plugin["imports"],
            },
            {
                "file": "modloader/.data/plugins/vcs/std.vcsasi.dll",
                "exports": module_plugin["exports"],
                "imports": module_plugin["imports"],
            },
        ],
        "config_templates": sorted(config_templates),
        "installation_layout": {
            "directory": "game-root",
            "core": "game-root/modloader.asi",
            "modloader": "game-root/modloader",
            "readme": "README.txt",
        },
    }
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
