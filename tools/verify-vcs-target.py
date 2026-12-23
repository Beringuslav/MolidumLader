#!/usr/bin/env python3
"""Read-only verifier for the supplied VCS 20th Anniversary Edition executable.

Checks PE identity, SCM signatures, and verified VCS DAT/streaming entry
points. It does not load, patch, or execute the game. No third-party Python packages are required.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
from pathlib import Path

EXPECTED = {
    "machine": 0x8664,
    "optional_magic": 0x20B,
    "timestamp": 0x6B2233C4,
    "image_size": 0x2609000,
    "sha256": "e8805d4fbb57817c6f020e9368e079344eae70d9c0323878696f123d7b4f88b7",
    "fnv1a64": 0x4C051B2262126954,
}

EXPECTED_FUNCTIONS = {
    "scm_space_global": (0x52328F, 0x523270, 0x5232C8),
    "process_one_command_body": (0x522F21, 0x522E80, 0x5231A5),
    "collect_params_body": (0x50DABF, 0x50DA90, 0x50DCBC),
    "get_var_ptr_body": (0x50E133, 0x50E100, 0x50E3D1),
    "update_compare_body": (0x52470A, 0x5246E0, 0x524851),
    "start_new_script_body": (0x52415E, 0x524140, 0x5241DA),
    "dat_directive_parser": (0x5E4E20, 0x5E4E20, 0x5E5251),
    "streaming_setup": (0x62DB60, 0x62DB60, 0x62E113),
    "gta3_img_pair_loader": (0x819320, 0x819320, 0x8193F2),
    "txd_img_directory_loader": (0x8196C0, 0x8196C0, 0x8197E8),
    "txd_img_archive_loader": (0x879D90, 0x879D90, 0x87A2D0),
}

VCS_DAT_DIRECTIVES = (
    "EXIT", "IMAGEPATH", "TEXDICTION", "COLFILE", "MODELFILE",
    "HIERFILE", "IDE", "IPL", "SPLASH", "CDIMAGE",
)
VCS_DAT_UNSUPPORTED_DIRECTIVES = ("MAPZONE",)
VCS_FONT_DAT_MARKERS = (
    "DATA\\FONTS.DAT", "[TOTAL_FONTS]", "[FONT_ID]",
    "[REPLACEMENT_SPACE_CHAR]", "[PROP]", "[UNPROP]",
)

SIGNATURES = {
    "scm_space_global": "48 8B 85 00 01 00 00 8B 00 48 8B 0D ?? ?? ?? ?? 0F B6 04 01 88 45 04",
    "process_one_command_body": "81 7D 24 F2 04 00 00 75 17 8B 55 24 48 8B 8D E0 01 00 00",
    "collect_params_body": "0F B7 85 00 01 00 00 66 89 85 C0 00 00 00 0F B7 85 00 01 00 00 66 FF C8 66 89 85 00 01 00 00",
    "get_var_ptr_body": "0F B6 45 04 3D E6 00 00 00 0F 8C",
    "update_compare_body": "0F B6 80 10 02 00 00 85 C0 74 2E 0F B6 85 F8 00 00 00",
    "start_new_script_body": "48 8B 05 ?? ?? ?? ?? 48 89 45 08 E8 ?? ?? ?? ?? 48 8D 15 ?? ?? ?? ?? 48 8B 4D 08 E8 ?? ?? ?? ?? 48 8B 45 08 8B 0D",
    "dat_directive_parser": "48 89 4C 24 08 55 57 48 81 EC 38 02 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 56 00 00 00 B8 CC CC CC CC F3 AB 48 8B 8C 24 58 02 00 00 48 8B 05 95 96 6D 00 48 33 C5 48 89 85 00 02 00 00 48 8D 0D",
    "streaming_setup": "48 89 4C 24 08 55 57 48 81 EC 48 01 00 00 48 8D 6C 24 20 48 8D 0D 6C 0A F7 01 E8 15 38 D8 FF E8 E4 9B D7 FF 48 8B 95 40 01 00 00 48 8D 0D 56 A9",
    "gta3_img_pair_loader": "48 89 54 24 10 48 89 4C 24 08 55 57 48 81 EC 48 01 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 1A 00 00 00 B8 CC CC CC CC F3 AB 48 8B 8C 24 68 01 00 00 48 8B 05 90 51 4A 00 48 33 C5 48 89 85 18 01 00 00 48 8D 0D BE 88 D8 01 E8 26 80 B9 FF 48 8D",
    "txd_img_directory_loader": "40 55 57 48 81 EC B8 01 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 36 00 00 00 B8 CC CC CC CC F3 AB 48 8D 0D 40 85 D8 01 E8 A8 7C B9 FF C6 85 B4 00",
    "txd_img_archive_loader": "40 55 57 48 81 EC B8 04 00 00 48 8D 6C 24 20 48 8D 7C 24 20 B9 C6 00 00 00 B8 CC CC CC CC F3 AB 48 8B 05 31 47 44 00 48 33 C5 48 89 85 80 04 00",
}


def need(data: bytes, offset: int, size: int, what: str) -> bytes:
    if offset < 0 or size < 0 or offset + size > len(data):
        raise ValueError(f"truncated or invalid {what}")
    return data[offset:offset + size]


def parse_pe(data: bytes):
    if need(data, 0, 2, "DOS header") != b"MZ":
        raise ValueError("not an MZ/PE executable")
    pe = struct.unpack_from("<I", need(data, 0x3C, 4, "e_lfanew"))[0]
    if need(data, pe, 4, "PE signature") != b"PE\0\0":
        raise ValueError("invalid PE signature")
    machine, section_count, timestamp, _, _, optional_size, _ = struct.unpack_from(
        "<HHIIIHH", need(data, pe + 4, 20, "COFF header")
    )
    opt = pe + 24
    magic = struct.unpack_from("<H", need(data, opt, 2, "optional header"))[0]
    if magic != 0x20B:
        raise ValueError(f"expected PE32+, got optional-header magic 0x{magic:04X}")
    image_base = struct.unpack_from("<Q", need(data, opt + 24, 8, "image base"))[0]
    image_size = struct.unpack_from("<I", need(data, opt + 56, 4, "image size"))[0]
    entrypoint_rva = struct.unpack_from("<I", need(data, opt + 16, 4, "entry point"))[0]
    number_dirs = struct.unpack_from("<I", need(data, opt + 108, 4, "directory count"))[0]
    directories = [
        struct.unpack_from("<II", need(data, opt + 112 + i * 8, 8, "data directory"))
        for i in range(min(number_dirs, 16))
    ]
    sections = []
    section_offset = opt + optional_size
    for i in range(section_count):
        h = need(data, section_offset + i * 40, 40, "section header")
        name = h[:8].split(b"\0", 1)[0].decode("ascii", "replace")
        virtual_size, virtual_address, raw_size, raw_ptr = struct.unpack_from("<IIII", h, 8)
        characteristics = struct.unpack_from("<I", h, 36)[0]
        sections.append({
            "name": name, "va": virtual_address, "vs": virtual_size,
            "raw_size": raw_size, "raw_ptr": raw_ptr, "flags": characteristics,
        })
    return {
        "machine": machine, "timestamp": timestamp, "optional_magic": magic,
        "image_base": image_base, "image_size": image_size,
        "entrypoint_rva": entrypoint_rva,
        "directories": directories, "sections": sections,
    }


def rva_to_offset(rva: int, sections, file_size: int):
    for sec in sections:
        if sec["va"] <= rva < sec["va"] + max(sec["vs"], sec["raw_size"]):
            delta = rva - sec["va"]
            if delta >= sec["raw_size"]:
                return None
            offset = sec["raw_ptr"] + delta
            return offset if offset < file_size else None
    return None


def parse_pattern(signature: str):
    values, masks = [], []
    for token in signature.split():
        if token in ("?", "??", "*"):
            values.append(0)
            masks.append(0)
        else:
            if len(token) != 2:
                raise ValueError(f"invalid signature token: {token}")
            values.append(int(token, 16))
            masks.append(0xFF)
    return values, masks


def scan(data: bytes, pe, signature: str):
    values, masks = parse_pattern(signature)
    hits = []
    for section in pe["sections"]:
        if not (section["flags"] & 0x20000000) or not section["raw_size"]:
            continue
        start = section["raw_ptr"]
        end = start + section["raw_size"]
        last = end - len(values)
        for offset in range(start, max(start, last + 1)):
            if all(not mask or data[offset + i] == value
                   for i, (value, mask) in enumerate(zip(values, masks))):
                hits.append(section["va"] + offset - start)
    return hits


def executable_range(rva: int, size: int, pe):
    if size <= 0 or rva < 0:
        return False
    return any(
        section["flags"] & 0x20000000
        and section["va"] <= rva
        and rva + size <= section["va"] + section["vs"]
        for section in pe["sections"]
    )


def empty_exception_directory(data: bytes, pe):
    if len(pe["directories"]) <= 3:
        return False
    pdata_rva, pdata_size = pe["directories"][3]
    if not pdata_rva or pdata_size < 12:
        return False
    offset = rva_to_offset(pdata_rva, pe["sections"], len(data))
    return offset is not None and offset + pdata_size <= len(data) and not any(
        data[offset:offset + pdata_size]
    )


def function_bounds(rva: int, data: bytes, pe, expected=None):
    if len(pe["directories"]) <= 3:
        return None
    pdata_rva, pdata_size = pe["directories"][3]
    if not pdata_rva or pdata_size < 12:
        return None
    offset = rva_to_offset(pdata_rva, pe["sections"], len(data))
    if offset is None:
        return None

    if empty_exception_directory(data, pe):
        if expected is None:
            return None
        begin, end = expected
        end_offset = rva_to_offset(end, pe["sections"], len(data))
        if (begin <= rva < end and end_offset is not None
                and executable_range(begin, end - begin + 1, pe)
                and data[end_offset] == 0xCC):
            return {
                "begin_rva": begin, "end_rva": end, "unwind_rva": None,
                "source": "unique_signature_and_int3_boundary",
            }
        return None

    count = pdata_size // 12
    lo, hi = 0, count
    while lo < hi:
        mid = (lo + hi) // 2
        begin, _, _ = struct.unpack_from("<III", data, offset + mid * 12)
        if begin <= rva:
            lo = mid + 1
        else:
            hi = mid
    if lo == 0:
        return None
    begin, end, unwind = struct.unpack_from("<III", data, offset + (lo - 1) * 12)
    if not begin <= rva < end:
        return None
    return {
        "begin_rva": begin, "end_rva": end, "unwind_rva": unwind,
        "source": "exception_directory",
    }



def imported_iat_slots(data: bytes, pe, target_dll: str, wanted_names):
    if len(pe["directories"]) <= 1:
        return {}
    import_rva, import_size = pe["directories"][1]
    descriptor_offset = rva_to_offset(import_rva, pe["sections"], len(data))
    if descriptor_offset is None:
        return {}
    found = {}
    limit = import_size // 20 if import_size else 4096
    for index in range(limit):
        descriptor = descriptor_offset + index * 20
        if descriptor + 20 > len(data):
            break
        original_thunk, _, _, name_rva, first_thunk = struct.unpack_from("<IIIII", data, descriptor)
        if not any((original_thunk, name_rva, first_thunk)):
            break
        name_offset = rva_to_offset(name_rva, pe["sections"], len(data))
        if name_offset is None:
            continue
        dll_end = data.find(b"\0", name_offset)
        if dll_end < 0:
            continue
        dll_name = data[name_offset:dll_end].decode("ascii", "replace")
        if dll_name.lower() != target_dll.lower():
            continue
        lookup_rva = original_thunk or first_thunk
        lookup_offset = rva_to_offset(lookup_rva, pe["sections"], len(data))
        if lookup_offset is None:
            continue
        for thunk_index in range(4096):
            thunk_offset = lookup_offset + thunk_index * 8
            if thunk_offset + 8 > len(data):
                break
            value = struct.unpack_from("<Q", data, thunk_offset)[0]
            if value == 0:
                break
            if value & (1 << 63):
                continue
            import_name_offset = rva_to_offset(value & 0x7FFFFFFF, pe["sections"], len(data))
            if import_name_offset is None or import_name_offset + 2 >= len(data):
                continue
            import_name_start = import_name_offset + 2
            import_name_end = data.find(b"\0", import_name_start)
            if import_name_end < 0:
                continue
            import_name = data[import_name_start:import_name_end].decode("ascii", "replace")
            if import_name in wanted_names:
                found[import_name] = first_thunk + thunk_index * 8
    return found



def verify_rtti_vtables(data: bytes, pe):
    expected = {
        "CEntity": {
            "type_name": ".?AVCEntity@@", "td_rva": 0xCC0FA8, "col_rva": 0xC3D538,
            "vtable_rva": 0xB72E08, "slots": 18,
            "prefix": [0x3AA94F, 0x3B121D, 0x3A8965, 0x3A7588],
            "last": 0x3A3415, "bases": ["CEntity", "CPlaceable"],
        },
        "CBuilding": {
            "type_name": ".?AVCBuilding@@", "td_rva": 0xCC0FF8, "col_rva": 0xC3D190,
            "vtable_rva": 0xB60B08, "slots": 19,
            "prefix": [0x3AA94F, 0x3AF93B, 0x3A8965, 0x3A7588],
            "last": 0x3A6430, "bases": ["CBuilding", "CEntity", "CPlaceable"],
        },
        "CTreadable": {
            "type_name": ".?AVCTreadable@@", "td_rva": 0xCC1020, "col_rva": 0xC3D230,
            "vtable_rva": 0xB60BC8, "slots": 19,
            "prefix": [0x3AA94F, 0x3A5BFC, 0x3A8965, 0x3A7588],
            "last": 0x3AAD05, "bases": ["CTreadable", "CBuilding", "CEntity", "CPlaceable"],
        },
        "CDummy": {
            "type_name": ".?AVCDummy@@", "td_rva": 0xCC1048, "col_rva": 0xC3D2D8,
            "vtable_rva": 0xB60C88, "slots": 18,
            "prefix": [0x3AA94F, 0x3A9829, 0x3ADD0C, 0x3A4347],
            "last": 0x3A3415, "bases": ["CDummy", "CEntity", "CPlaceable"],
        },
        "CDummyObject": {
            "type_name": ".?AVCDummyObject@@", "td_rva": 0xCC1070, "col_rva": 0xC3D378,
            "vtable_rva": 0xB60D40, "slots": 18,
            "prefix": [0x3AA94F, 0x3A7EB6, 0x3ADD0C, 0x3A4347],
            "last": 0x3A3415, "bases": ["CDummyObject", "CDummy", "CEntity", "CPlaceable"],
        },
        "CPhysical": {
            "type_name": ".?AVCPhysical@@", "td_rva": 0xCC10F8, "col_rva": 0xC3D5D8,
            "vtable_rva": 0xB75040, "slots": 19,
            "prefix": [0x3AA94F, 0x3B0967, 0x3AF62F, 0x3AC0A6],
            "last": 0x3B0877, "bases": ["CPhysical", "CEntity", "CPlaceable"],
        },
        "CCutsceneObject": {
            "type_name": ".?AVCCutsceneObject@@", "td_rva": 0xCC13F8, "col_rva": 0xC3DE20,
            "vtable_rva": 0xB798D0, "slots": 19,
            "prefix": [0x3AA94F, 0x3A91FD, 0x3AF62F, 0x3AC0A6],
            "last": 0x3B0877, "bases": ["CCutsceneObject", "CObject", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CObject": {
            "type_name": ".?AVCObject@@", "td_rva": 0xCC1428, "col_rva": 0xC3DF48,
            "vtable_rva": 0xB7A420, "slots": 19,
            "prefix": [0x3AA94F, 0x3B1E52, 0x3AF62F, 0x3AC0A6],
            "last": 0x3B0877, "bases": ["CObject", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CProjectile": {
            "type_name": ".?AVCProjectile@@", "td_rva": 0xCC1450, "col_rva": 0xC3DF78,
            "vtable_rva": 0xB7BC18, "slots": 19,
            "prefix": [0x3AA94F, 0x3ACE8E, 0x3AF62F, 0x3AC0A6],
            "last": 0x3B0877, "bases": ["CProjectile", "CObject", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CStingerSegment": {
            "type_name": ".?AVCStingerSegment@@", "td_rva": 0xCC1478, "col_rva": 0xC3E028,
            "vtable_rva": 0xB7C128, "slots": 19,
            "prefix": [0x3AA94F, 0x3A467B, 0x3AF62F, 0x3AC0A6],
            "last": 0x3B0877, "bases": ["CStingerSegment", "CObject", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CCivilianPed": {
            "type_name": ".?AVCCivilianPed@@", "td_rva": 0xCC14A8, "col_rva": 0xC3E0D8,
            "vtable_rva": 0xB7C660, "slots": 22,
            "prefix": [0x3AA94F, 0x3A7DEE, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A77C7, "bases": ["CCivilianPed", "CPed", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CPed": {
            "type_name": ".?AVCPed@@", "td_rva": 0xCC14D8, "col_rva": 0xC3E360,
            "vtable_rva": 0xB83C90, "slots": 22,
            "prefix": [0x3AA94F, 0x3ADF7D, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A77C7, "bases": ["CPed", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CCopPed": {
            "type_name": ".?AVCCopPed@@", "td_rva": 0xCC14F8, "col_rva": 0xC3E200,
            "vtable_rva": 0xB7CE20, "slots": 22,
            "prefix": [0x3AA94F, 0x3B15AB, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A77C7, "bases": ["CCopPed", "CPed", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CEmergencyPed": {
            "type_name": ".?AVCEmergencyPed@@", "td_rva": 0xCC1520, "col_rva": 0xC3E2B0,
            "vtable_rva": 0xB7D0A8, "slots": 22,
            "prefix": [0x3AA94F, 0x3A7F92, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A77C7, "bases": ["CEmergencyPed", "CPed", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CPlayerPed": {
            "type_name": ".?AVCPlayerPed@@", "td_rva": 0xCC16B8, "col_rva": 0xC3E778,
            "vtable_rva": 0xB8D830, "slots": 22,
            "prefix": [0x3AA94F, 0x3A4059, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A9E5F, "bases": ["CPlayerPed", "CPed", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CAutomobile": {
            "type_name": ".?AVCAutomobile@@", "td_rva": 0xCC1708, "col_rva": 0xC3E8A0,
            "vtable_rva": 0xBABED8, "slots": 42,
            "prefix": [0x3AA94F, 0x3A4FE5, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A3267, "bases": ["CAutomobile", "CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CBike": {
            "type_name": ".?AVCBike@@", "td_rva": 0xCC1730, "col_rva": 0xC3E950,
            "vtable_rva": 0xBAE480, "slots": 42,
            "prefix": [0x3AA94F, 0x3AC849, 0x3AF62F, 0x3AC0A6],
            "last": 0x3AB692, "bases": ["CBike", "CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CBoat": {
            "type_name": ".?AVCBoat@@", "td_rva": 0xCC1758, "col_rva": 0xC3EA00,
            "vtable_rva": 0xBAF9B8, "slots": 42,
            "prefix": [0x3AA94F, 0x3A65F7, 0x3AF62F, 0x3AC0A6],
            "last": 0x3B1D2B, "bases": ["CBoat", "CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CHeli": {
            "type_name": ".?AVCHeli@@", "td_rva": 0xCC1780, "col_rva": 0xC3EAB0,
            "vtable_rva": 0xBB1EF0, "slots": 42,
            "prefix": [0x3AE9B4, 0x3A6200, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A3B95, "bases": ["CHeli", "CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CPlane": {
            "type_name": ".?AVCPlane@@", "td_rva": 0xCC17A8, "col_rva": 0xC3EB60,
            "vtable_rva": 0xBB2AD8, "slots": 42,
            "prefix": [0x3AA94F, 0x3AC600, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A3B95, "bases": ["CPlane", "CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CTrain": {
            "type_name": ".?AVCTrain@@", "td_rva": 0xCC17D0, "col_rva": 0xC3EC10,
            "vtable_rva": 0xBB2D08, "slots": 42,
            "prefix": [0x3AA94F, 0x3A81B8, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A3B95, "bases": ["CTrain", "CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
        "CVehicle": {
            "type_name": ".?AVCVehicle@@", "td_rva": 0xCC16E0, "col_rva": 0xC3ECC0,
            "vtable_rva": 0xBB44B8, "slots": 42,
            "prefix": [0x3AA94F, 0x3A7C36, 0x3AF62F, 0x3AC0A6],
            "last": 0x3A3B95, "bases": ["CVehicle", "CPhysical", "CEntity", "CPlaceable"],
        },
    }

    def cstring_at_rva(rva):
        offset = rva_to_offset(rva, pe["sections"], len(data))
        if offset is None:
            return None
        end = data.find(bytes([0]), offset)
        if end < 0:
            return None
        return data[offset:end].decode("ascii", "replace")

    def executable_rva(rva):
        return any(
            section["flags"] & 0x20000000
            and section["va"] <= rva < section["va"] + section["vs"]
            for section in pe["sections"]
        )

    results = {}
    all_ok = True
    image_base = pe["image_base"]

    for class_name, expected_info in expected.items():
        type_name = expected_info["type_name"]
        needle = type_name.encode("ascii") + bytes([0])
        type_hits = []
        for section in pe["sections"]:
            if not section["raw_size"]:
                continue
            start = section["raw_ptr"]
            end = start + section["raw_size"]
            pos = start
            while True:
                pos = data.find(needle, pos, end)
                if pos < 0:
                    break
                type_hits.append(section["va"] + pos - start - 16)
                pos += 1
        td_rva = type_hits[0] if len(type_hits) == 1 else None

        col_hits = []
        if td_rva is not None:
            for section in pe["sections"]:
                if section["name"] != ".rdata" or section["raw_size"] < 24:
                    continue
                start = section["raw_ptr"]
                end = start + section["raw_size"] - 24
                for pos in range(start, end + 1, 4):
                    sig, offset, cd_offset, found_td, chd_rva, self_rva = struct.unpack_from("<IIIIII", data, pos)
                    col_rva = section["va"] + pos - start
                    if sig == 1 and found_td == td_rva and self_rva == col_rva:
                        col_hits.append((col_rva, chd_rva, offset, cd_offset))

        vtable_hits = []
        if len(col_hits) == 1:
            col_rva = col_hits[0][0]
            col_va = image_base + col_rva
            for section in pe["sections"]:
                if section["name"] != ".rdata" or section["raw_size"] < 8:
                    continue
                start = section["raw_ptr"]
                end = start + section["raw_size"] - 8
                for pos in range(start, end + 1, 8):
                    if struct.unpack_from("<Q", data, pos)[0] == col_va:
                        vtable_hits.append(section["va"] + pos - start + 8)

        vtable_rva = vtable_hits[0] if len(vtable_hits) == 1 else None
        function_rvas = []
        if vtable_rva is not None:
            table_offset = rva_to_offset(vtable_rva, pe["sections"], len(data))
            if table_offset is not None:
                for index in range(64):
                    pos = table_offset + index * 8
                    if pos + 8 > len(data):
                        break
                    value = struct.unpack_from("<Q", data, pos)[0]
                    if not (image_base <= value < image_base + pe["image_size"]):
                        break
                    function_rva = value - image_base
                    if not executable_rva(function_rva):
                        break
                    function_rvas.append(function_rva)

        hierarchy = []
        if len(col_hits) == 1:
            chd_rva = col_hits[0][1]
            chd_offset = rva_to_offset(chd_rva, pe["sections"], len(data))
            if chd_offset is not None and chd_offset + 16 <= len(data):
                _, _, base_count, base_array_rva = struct.unpack_from("<IIII", data, chd_offset)
                base_array_offset = rva_to_offset(base_array_rva, pe["sections"], len(data))
                if base_array_offset is not None:
                    for index in range(min(base_count, 32)):
                        bcd_rva = struct.unpack_from("<I", data, base_array_offset + index * 4)[0]
                        bcd_offset = rva_to_offset(bcd_rva, pe["sections"], len(data))
                        if bcd_offset is None:
                            hierarchy = []
                            break
                        base_td_rva = struct.unpack_from("<I", data, bcd_offset)[0]
                        base_type = cstring_at_rva(base_td_rva + 16)
                        if not base_type or not base_type.startswith(".?AV") or not base_type.endswith("@@"):
                            hierarchy = []
                            break
                        hierarchy.append(base_type[4:-2])

        ok = (
            len(type_hits) == 1 and td_rva == expected_info["td_rva"]
            and len(col_hits) == 1 and col_hits[0][0] == expected_info["col_rva"]
            and len(vtable_hits) == 1 and vtable_rva == expected_info["vtable_rva"]
            and len(function_rvas) == expected_info["slots"]
            and function_rvas[:4] == expected_info["prefix"]
            and function_rvas[-1] == expected_info["last"]
            and hierarchy == expected_info["bases"]
        )
        all_ok = all_ok and ok
        results[class_name] = {
            "type_descriptor_rva": td_rva,
            "complete_object_locator_rva": col_hits[0][0] if len(col_hits) == 1 else None,
            "vtable_rva": vtable_rva,
            "slot_count": len(function_rvas),
            "first_slots_rva": function_rvas[:4],
            "last_slot_rva": function_rvas[-1] if function_rvas else None,
            "base_hierarchy": hierarchy,
            "expected_match": ok,
        }

    return all_ok, results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("exe", type=Path, help="path to gta_vcs.exe")
    args = parser.parse_args()
    data = args.exe.read_bytes()
    pe = parse_pe(data)

    fnv = 0xCBF29CE484222325
    for byte in data:
        fnv = ((fnv ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    identity = {
        "machine": pe["machine"], "optional_magic": pe["optional_magic"],
        "timestamp": pe["timestamp"], "image_size": pe["image_size"],
        "image_base": pe["image_base"], "sha256": hashlib.sha256(data).hexdigest(),
        "fnv1a64": fnv,
    }

    native_dat_directives = {
        name: data.find(name.encode("ascii")) >= 0 for name in VCS_DAT_DIRECTIVES
    }
    unsupported_dat_directives = {
        name: data.find(name.encode("ascii")) >= 0
        for name in VCS_DAT_UNSUPPORTED_DIRECTIVES
    }
    native_dat_directives_ok = (
        all(native_dat_directives.values()) and
        not any(unsupported_dat_directives.values())
    )
    font_dat_markers = {
        marker: data.find(marker.encode("ascii")) >= 0
        for marker in VCS_FONT_DAT_MARKERS
    }
    font_dat_markers_ok = all(font_dat_markers.values())

    matches = {name: scan(data, pe, sig) for name, sig in SIGNATURES.items()}
    signatures = {}
    checks = []
    for name, hits in matches.items():
        bounds = function_bounds(hits[0], data, pe) if len(hits) == 1 else None
        expected_hit, expected_begin, expected_end = EXPECTED_FUNCTIONS[name]
        ok = (
            len(hits) == 1 and hits[0] == expected_hit and bounds is not None
            and bounds["begin_rva"] == expected_begin
            and bounds["end_rva"] == expected_end
        )
        checks.append(ok)
        signatures[name] = {
            "count": len(hits), "hits_rva": hits,
            "function": bounds, "expected_match": ok,
        }

    global_rva = None
    scm_hits = matches["scm_space_global"]
    if len(scm_hits) == 1:
        instruction_rva = scm_hits[0] + 9
        instruction_offset = rva_to_offset(instruction_rva, pe["sections"], len(data))
        if instruction_offset is not None:
            displacement = struct.unpack_from("<i", data, instruction_offset + 3)[0]
            global_rva = instruction_rva + 7 + displacement

    entrypoint_offset = rva_to_offset(pe["entrypoint_rva"], pe["sections"], len(data))
    entrypoint_target = None
    entrypoint_signature_hits = []
    entrypoint_function = None
    if entrypoint_offset is not None and data[entrypoint_offset] == 0xE9:
        entrypoint_disp = struct.unpack_from("<i", data, entrypoint_offset + 1)[0]
        entrypoint_target = pe["entrypoint_rva"] + 5 + entrypoint_disp
        entrypoint_signature = "48 89 4C 24 08 48 83 EC 28 E8 ?? ?? ?? ?? 48 83 C4 28 C3"
        entrypoint_signature_hits = scan(data, pe, entrypoint_signature)
        entrypoint_function = function_bounds(entrypoint_target, data, pe)
    entrypoint_ok = (
        pe["entrypoint_rva"] == 0x3AC78B and entrypoint_target == 0x9DD8C0
        and entrypoint_signature_hits == [0x9DD8C0]
        and entrypoint_function is not None
        and entrypoint_function["begin_rva"] == 0x9DD8C0
        and entrypoint_function["end_rva"] == 0x9DD8D3
    )

    expected_file_api_iat = {
        "CreateFileA": 0x2597358,
        "CreateFileW": 0x2597588,
        "FindFirstFileA": 0x25973A0,
        "FindFirstFileExW": 0x25973F0,
        "ReadFile": 0x2597140,
        "GetFileSize": 0x2597138,
        "SetFilePointerEx": 0x2597150,
        "DeleteFileA": 0x25971F8,
    }
    file_api_iat = imported_iat_slots(
        data, pe, "KERNEL32.dll", set(expected_file_api_iat)
    )
    file_api_iat_ok = file_api_iat == expected_file_api_iat

    expected_d3d9_iat = {"Direct3DCreate9": 0x2597A78}
    d3d9_iat = imported_iat_slots(data, pe, "D3D9.dll", set(expected_d3d9_iat))
    d3d9_iat_ok = d3d9_iat == expected_d3d9_iat

    rtti_vtables_ok, rtti_vtables = verify_rtti_vtables(data, pe)
    identity_ok = all(identity[key] == value for key, value in EXPECTED.items())
    signatures_ok = all(checks)
    global_section = next((
        section["name"] for section in pe["sections"]
        if global_rva is not None
        and section["va"] <= global_rva < section["va"] + max(section["vs"], section["raw_size"])
    ), None)

    report = {
        "file": str(args.exe), "file_size": len(data), "identity": identity,
        "expected_identity_match": identity_ok,
        "entrypoint": {
            "rva": pe["entrypoint_rva"], "jump_target_rva": entrypoint_target,
            "wrapper_signature_hits": entrypoint_signature_hits,
            "function": entrypoint_function, "expected_match": entrypoint_ok,
        },
        "scm_and_streaming_signatures": signatures,
        "native_dat_directive_strings": native_dat_directives,
        "unsupported_dat_directive_strings": unsupported_dat_directives,
        "native_dat_directive_strings_match": native_dat_directives_ok,
        "native_font_dat_markers": font_dat_markers,
        "native_font_dat_markers_match": font_dat_markers_ok,
        "file_api_iat_rvas": file_api_iat,
        "file_api_iat_match": file_api_iat_ok,
        "d3d9_iat_rvas": d3d9_iat,
        "d3d9_iat_match": d3d9_iat_ok,
        "rtti_vtables": rtti_vtables,
        "rtti_vtables_match": rtti_vtables_ok,
        "scm_global_pointer_slot_rva": global_rva,
        "scm_global_slot_section": global_section,
        "all_scm_and_streaming_signatures_match_reference": signatures_ok,
        "warning": "Static PE/signature validation only; this does not prove runtime hook safety or mod compatibility.",
    }
    print(json.dumps(report, indent=2))
    if not identity_ok or not signatures_ok or not native_dat_directives_ok or not font_dat_markers_ok or not entrypoint_ok or not file_api_iat_ok or not d3d9_iat_ok or not rtti_vtables_ok or global_rva != 0x1925190 or global_section != ".data":
        raise SystemExit(2)


if __name__ == "__main__":
    main()
