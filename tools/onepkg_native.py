"""Convert supported ELF relocatable objects into the OneNB v1 wire format."""

from __future__ import annotations

import hashlib
import json
import re
import struct
import tempfile
import time
import uuid
import zlib
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from elftools.elf.elffile import ELFFile
from elftools.elf.relocation import RelocationSection
from elftools.elf.sections import SymbolTableSection

from onepkg_format import (
    MAX_U32,
    PERMISSION_PATTERN,
    FormatError,
    _atomic_replace,
    _string,
    _unique_strings,
    _version,
    read_json,
)

HEADER = struct.Struct("<IBBBBIIIII16sI3II")
SECTION = struct.Struct("<BBHIII")
RELOCATION = struct.Struct("<IBBBB")
SYMBOL = struct.Struct("<IIHH")
MAGIC = 0x454F4E42
ABI_VERSION = 2
ARCH = {"xtensa": (1, "EM_XTENSA", 32), "riscv32": (2, "EM_RISCV", 32),
        "x86_64": (3, "EM_X86_64", 64)}
TEXT, RODATA, DATA, BSS, RELOCS, EXPORTS, IMPORTS, META = range(1, 9)
ABS32, REL32, XTENSA_L32R = 1, 2, 4
RISCV_HI20, RISCV_LO12_I, RISCV_LO12_S = 5, 6, 7
RISCV_BRANCH, RISCV_JAL, RISCV_CALL, ADDEND = 8, 9, 10, 255
ABS64 = 11


@dataclass
class _Section:
    data: bytearray = field(default_factory=bytearray)
    bss_size: int = 0
    alignment: int = 1


def _align(value: int, alignment: int) -> int:
    return (value + alignment - 1) & -alignment


def _patch_xtensa_branch(target: bytearray, patch: int, destination: int) -> None:
    if patch < 0 or patch + 2 > len(target):
        raise FormatError("Xtensa instruction outside target section")
    word = int.from_bytes(target[patch:patch + 2], "little")
    delta = destination - (patch + 4)
    if word & 0xCF in (0x8C, 0xCC):
        if not 0 <= delta <= 63:
            raise FormatError("Xtensa narrow branch is out of range")
        word = (word & ~0xF030) | ((delta & 15) << 12) | ((delta >> 4) << 4)
        struct.pack_into("<H", target, patch, word)
        return
    if patch + 3 > len(target):
        raise FormatError("Xtensa instruction outside target section")
    word = int.from_bytes(target[patch:patch + 3], "little")
    if word & 0x3F == 0x06:
        if not -(1 << 17) <= delta < (1 << 17):
            raise FormatError("Xtensa jump is out of range")
        word = (word & 0x3F) | ((delta & 0x3FFFF) << 6)
    elif word & 0x3F == 0x16:
        if not -(1 << 11) <= delta < (1 << 11):
            raise FormatError("Xtensa branch is out of range")
        word = (word & 0xFFF) | ((delta & 0xFFF) << 12)
    elif word & 0x3F == 0x26 or word & 0xF == 0x07:
        if not -128 <= delta <= 127:
            raise FormatError("Xtensa conditional branch is out of range")
        word = (word & 0xFFFF) | ((delta & 0xFF) << 16)
    elif word & 0xFF == 0x76 and (word >> 12) & 0xF in (8, 9, 10):
        if not 0 <= delta <= 255:
            raise FormatError("Xtensa loop is out of range")
        word = (word & 0xFFFF) | (delta << 16)
    elif word & 0xF == 0x05:
        delta = destination - ((patch + 4) & ~3)
        if delta % 4 or not -(1 << 19) <= delta < (1 << 19):
            raise FormatError("Xtensa call is unaligned or out of range")
        word = (word & 0x3F) | (((delta // 4) & 0x3FFFF) << 6)
    else:
        raise FormatError("unsupported Xtensa SLOT0_OP instruction")
    target[patch:patch + 3] = word.to_bytes(3, "little")


def _patch_riscv_compressed(target: bytearray, patch: int, destination: int,
                            elf_type: int) -> None:
    if patch < 0 or patch + 2 > len(target):
        raise FormatError("RISC-V compressed instruction outside target section")
    word = struct.unpack_from("<H", target, patch)[0]
    opcode = word >> 13
    delta = destination - patch
    if (patch | destination) & 1 or word & 3 != 1:
        raise FormatError("invalid RISC-V compressed instruction alignment")
    if elf_type == 44:
        if opcode not in (6, 7) or not -256 <= delta <= 254:
            raise FormatError("invalid or out-of-range RISC-V compressed branch")
        imm = delta & 0x1FF
        word = ((word & ~0x1C7C) | ((imm >> 8 & 1) << 12) |
                ((imm >> 3 & 3) << 10) | ((imm >> 6 & 3) << 5) |
                ((imm >> 1 & 3) << 3) | ((imm >> 5 & 1) << 2))
    else:
        if opcode not in (1, 5) or not -2048 <= delta <= 2046:
            raise FormatError("invalid or out-of-range RISC-V compressed jump")
        imm = delta & 0xFFF
        word = ((word & ~0x1FFC) | ((imm >> 11 & 1) << 12) |
                ((imm >> 4 & 1) << 11) | ((imm >> 8 & 3) << 9) |
                ((imm >> 10 & 1) << 8) | ((imm >> 6 & 1) << 7) |
                ((imm >> 7 & 1) << 6) | ((imm >> 1 & 7) << 3) |
                ((imm >> 5 & 1) << 2))
    struct.pack_into("<H", target, patch, word)


def _kind(name: str) -> int | None:
    if name == ".text" or name.startswith((".text.", ".literal")):
        return TEXT
    if name == ".rodata" or name.startswith((".rodata.", ".srodata")):
        return RODATA
    if name in (".data", ".sdata") or name.startswith((".data.", ".sdata.")):
        return DATA
    if name in (".bss", ".sbss") or name.startswith((".bss.", ".sbss.")):
        return BSS
    return None


def _validate_meta(meta: dict[str, Any]) -> tuple[uuid.UUID, int, int]:
    try:
        _string(meta["name"], "meta.name", 128)
        _version(meta["version"], "meta.version")
        raw_uuid = _string(meta["uuid"], "meta.uuid", 36)
        ident = uuid.UUID(raw_uuid)
        if str(ident) != raw_uuid.lower():
            raise FormatError("meta.uuid must use the canonical form")
        if type(meta["abi"]) is not int or meta["abi"] != ABI_VERSION:
            raise FormatError(f"meta.abi must be {ABI_VERSION}")
        ram = meta["ram_required"]
        if type(ram) is not int or not 0 <= ram <= MAX_U32:
            raise FormatError("meta.ram_required must be a nonnegative uint32")
        permissions = _unique_strings(meta["permissions"], "meta.permissions", 16)
        if any(not PERMISSION_PATTERN.fullmatch(p) for p in permissions):
            raise FormatError("invalid native permission")
        quotas = [p for p in permissions if p.startswith("mem_")]
        if (len(quotas) > 1 or any(
                not re.fullmatch(r"mem_[0-9]+k", p) or
                not 0 < int(p[4:-1]) <= MAX_U32 // 1024 for p in quotas)):
            raise FormatError("invalid native memory quota")
        provides = _unique_strings(meta["provides_lua"], "meta.provides_lua", 32)
        for item in provides:
            _string(item, "meta.provides_lua item", 128)
        flags = meta.get("flags", 0)
        if type(flags) is not int or not 0 <= flags <= 15:
            raise FormatError("meta.flags must be in the range 0..15")
        if provides:
            flags |= 8
        if meta.get("deps"):
            raise FormatError("native libraries cannot depend on other libraries")
        return ident, ram, flags
    except KeyError as exc:
        raise FormatError(f"missing native metadata field: {exc.args[0]}") from exc
    except ValueError as exc:
        if isinstance(exc, FormatError):
            raise
        raise FormatError(f"invalid native metadata: {exc}") from exc


def _symbol_block(symbols: list[tuple[str, int, int]]) -> bytes:
    entries = bytearray()
    strings = bytearray()
    base = 4 + len(symbols) * SYMBOL.size
    for name, value, kind in symbols:
        encoded = name.encode("utf-8")
        if not encoded or len(encoded) > 65535:
            raise FormatError("invalid native symbol name")
        entries.extend(SYMBOL.pack(base + len(strings), value, len(encoded), kind))
        strings.extend(encoded)
    return struct.pack("<I", len(symbols)) + entries + strings


def _permissions_allow(permission: str | None, meta: dict[str, Any]) -> bool:
    if permission is None:
        return True
    permissions = meta["permissions"]
    if permission == "mem":
        return any(p == "mem" or p.startswith("mem_") for p in permissions)
    if permission == "lua":
        return bool(meta["provides_lua"]) or "lua" in permissions
    return permission in permissions


def _atomic_write(output: Path, data: bytes) -> None:
    output = output.resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    temp_name: str | None = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, delete=False) as temp:
            temp_name = temp.name
            temp.write(data)
        _atomic_replace(temp_name, output)
        temp_name = None
    finally:
        if temp_name is not None:
            Path(temp_name).unlink(missing_ok=True)


def pack_lib(
    source: Path,
    output: Path,
    arch: str,
    meta_path: Path,
    export_names: list[str],
    import_names: list[str],
    *,
    sign_key: Path | None = None,
    timestamp: int | None = None,
) -> None:
    if arch not in ARCH:
        raise FormatError(f"unsupported architecture: {arch}")
    meta = read_json(meta_path)
    ident, ram, flags = _validate_meta(meta)
    whitelist_data = read_json(Path(__file__).with_name("one_api_whitelist.json"))
    if whitelist_data.get("abi") != ABI_VERSION:
        raise FormatError("OneAPI whitelist ABI does not match the packer")
    whitelist = whitelist_data["symbols"]
    declared_imports = set(import_names)
    for name in declared_imports:
        if name not in whitelist:
            raise FormatError(f"import is not in the OneAPI whitelist: {name}")
        if not _permissions_allow(whitelist[name]["permission"], meta):
            raise FormatError(f"import {name} requires permission {whitelist[name]['permission']}")
    if len(set(export_names)) != len(export_names):
        raise FormatError("duplicate export")
    wanted_exports = list(dict.fromkeys(["esnb_main", *export_names]))
    with source.open("rb") as stream:
        elf = ELFFile(stream)
        arch_id, machine, elf_class = ARCH[arch]
        if (elf.header["e_type"] != "ET_REL" or elf.header["e_machine"] != machine or
                elf.elfclass != elf_class or not elf.little_endian):
            raise FormatError(f"{source} is not a little-endian {arch} ELF relocatable object")
        sections = {kind: _Section() for kind in (TEXT, RODATA, DATA, BSS)}
        mapping: dict[int, tuple[int, int]] = {}
        elf_sections = list(elf.iter_sections())
        indices = list(range(len(elf_sections)))
        if arch == "xtensa":
            indices.sort(key=lambda i: 0 if elf_sections[i].name.startswith(".literal") else 1)
        for index in indices:
            sec = elf_sections[index]
            if not sec["sh_flags"] & 2:
                continue
            kind = _kind(sec.name)
            if kind is None:
                raise FormatError(f"unsupported allocated ELF section: {sec.name}")
            alignment = max(1, sec["sh_addralign"])
            if alignment > 65536 or alignment & (alignment - 1):
                raise FormatError(f"unsupported alignment in {sec.name}")
            target = sections[kind]
            target.alignment = max(target.alignment, alignment)
            if kind == BSS:
                if sec["sh_type"] != "SHT_NOBITS":
                    raise FormatError(f"{sec.name} is not a BSS section")
                offset = _align(target.bss_size, alignment)
                target.bss_size = offset + sec["sh_size"]
            else:
                if sec["sh_type"] != "SHT_PROGBITS":
                    raise FormatError(f"unsupported section type in {sec.name}")
                offset = _align(len(target.data), alignment)
                target.data.extend(bytes(offset - len(target.data)))
                target.data.extend(sec.data())
            mapping[index] = (kind, offset)
        if not sections[TEXT].data:
            raise FormatError("ELF object has no executable text")
        if ram < len(sections[DATA].data) + sections[BSS].bss_size:
            raise FormatError("meta.ram_required is smaller than data plus BSS")
        symbol_table = elf.get_section_by_name(".symtab")
        if not isinstance(symbol_table, SymbolTableSection):
            raise FormatError("ELF object has no symbol table")
        exports: list[tuple[str, int, int]] = []
        for name in wanted_exports:
            matches = [symbol for symbol in symbol_table.iter_symbols()
                       if symbol.name == name and symbol["st_shndx"] != "SHN_UNDEF"]
            if len(matches) != 1:
                raise FormatError(f"missing or ambiguous export: {name}")
            symbol = matches[0]
            loc = mapping.get(symbol["st_shndx"])
            if loc is None or loc[0] != TEXT or symbol["st_info"]["type"] != "STT_FUNC":
                raise FormatError(f"export {name} must be a function in .text")
            value = loc[1] + symbol["st_value"]
            if value >= len(sections[TEXT].data):
                raise FormatError(f"export {name} is outside .text")
            exports.append((name, value, 0))
        imports: list[tuple[str, int, int]] = []
        import_indices: dict[str, int] = {}
        records = bytearray()
        errors: list[str] = []
        hi_relocations: dict[tuple[int, int], tuple[Any, Any]] = {}
        relocation_sections = [sec for sec in elf_sections if isinstance(sec, RelocationSection)]
        if arch == "riscv32":
            for relsec in relocation_sections:
                target_index = relsec["sh_info"]
                if target_index not in mapping:
                    continue
                syms = elf.get_section(relsec["sh_link"])
                for rel in relsec.iter_relocations():
                    if rel["r_info_type"] == 23:
                        hi_relocations[(target_index, rel["r_offset"])] = (
                            syms.get_symbol(rel["r_info_sym"]), rel
                        )

        def resolve(symbol: Any, addend: int) -> tuple[int, int]:
            section_index = symbol["st_shndx"]
            if section_index == "SHN_UNDEF":
                name = symbol.name
                if name not in declared_imports or name not in whitelist:
                    raise FormatError(f"undeclared or non-whitelisted import: {name}")
                if name not in import_indices:
                    if len(imports) >= 128:
                        raise FormatError("OneNB supports at most 128 imports")
                    import_indices[name] = len(imports)
                    imports.append((name, 0, 0))
                return import_indices[name], addend
            if section_index not in mapping:
                raise FormatError(f"unsupported symbol section: {symbol.name or section_index}")
            target_kind, target_offset = mapping[section_index]
            return 0x80 | target_kind, addend + target_offset + symbol["st_value"]

        def local_text(symbol: Any, addend: int) -> int:
            section_index = symbol["st_shndx"]
            loc = mapping.get(section_index)
            if loc is None or loc[0] != TEXT:
                raise FormatError("relative branch must target local text")
            offset = symbol["st_value"] + addend
            if not 0 <= offset < elf_sections[section_index]["sh_size"]:
                raise FormatError("relative branch target outside ELF section")
            return loc[1] + offset

        for relsec in relocation_sections:
            target_index = relsec["sh_info"]
            if target_index not in mapping:
                continue
            target_kind, section_base = mapping[target_index]
            if target_kind == BSS:
                errors.append(f"{relsec.name}: BSS relocation target")
                continue
            syms = elf.get_section(relsec["sh_link"])
            for rel in relsec.iter_relocations():
                elf_type = rel["r_info_type"]
                if arch == "riscv32" and elf_type == 51:
                    continue
                patch = section_base + rel["r_offset"]
                target = sections[target_kind].data
                local_branch = (
                    arch == "riscv32" and elf_type in (44, 45) or
                    arch == "xtensa" and elf_type == 20 and
                    (patch >= len(target) or target[patch] & 15 != 1)
                )
                if local_branch:
                    try:
                        if target_kind != TEXT or not rel.is_RELA():
                            raise FormatError("relative branch requires explicit local text addend")
                        destination = local_text(syms.get_symbol(rel["r_info_sym"]),
                                                 rel["r_addend"])
                        if arch == "xtensa":
                            _patch_xtensa_branch(target, patch, destination)
                        else:
                            _patch_riscv_compressed(target, patch, destination, elf_type)
                    except FormatError as exc:
                        errors.append(f"{relsec.name}: {exc}")
                    continue
                mapping_table = {
                    "xtensa": {1: ABS32, 6: ABS32, 20: XTENSA_L32R},
                    "riscv32": {1: ABS32, 16: RISCV_BRANCH, 17: RISCV_JAL,
                                18: RISCV_CALL, 19: RISCV_CALL, 23: RISCV_HI20,
                                24: RISCV_LO12_I, 25: RISCV_LO12_S},
                    # ABS32 cannot encode the sign-extension constraint of R_X86_64_32S.
                    "x86_64": {1: ABS64, 2: REL32, 4: REL32, 10: ABS32},
                }[arch]
                if elf_type not in mapping_table:
                    errors.append(f"{relsec.name}: ELF relocation type {elf_type}")
                    continue
                typ = mapping_table[elf_type]
                width = 3 if typ == XTENSA_L32R else (8 if typ in (RISCV_CALL, ABS64) else 4)
                if patch < 0 or patch + width > len(target):
                    errors.append(f"{relsec.name}: relocation outside target section")
                    continue
                if typ == XTENSA_L32R and target[patch] & 15 != 1:
                    errors.append(f"{relsec.name}: SLOT0_OP is not an L32R instruction")
                    continue
                if rel.is_RELA():
                    addend = rel["r_addend"]
                    if arch == "xtensa" and elf_type == 1:
                        addend += struct.unpack_from("<i", target, patch)[0]
                elif arch == "xtensa" and elf_type == 6:
                    errors.append(f"{relsec.name}: Xtensa PLT relocation requires an explicit addend")
                    continue
                elif typ in (ABS32, REL32, ABS64):
                    addend = struct.unpack_from("<q" if typ == ABS64 else "<i",
                                                target, patch)[0]
                else:
                    errors.append(f"{relsec.name}: instruction relocation requires an explicit addend")
                    continue
                symbol = syms.get_symbol(rel["r_info_sym"])
                if typ in (RISCV_LO12_I, RISCV_LO12_S):
                    pair = hi_relocations.get((symbol["st_shndx"], symbol["st_value"]))
                    if pair is None or symbol["st_shndx"] != target_index:
                        errors.append(f"{relsec.name}: missing paired PCREL_HI20")
                        continue
                    symbol, high = pair
                    addend += (high["r_addend"] if high.is_RELA() else 0)
                    addend += rel["r_offset"] - high["r_offset"]
                if typ == REL32:
                    addend += 4
                try:
                    sym_index, addend = resolve(symbol, addend)
                except FormatError as exc:
                    errors.append(f"{relsec.name}: {exc}")
                    continue
                bits = 64 if typ == ABS64 else 32
                if not -(2**(bits - 1)) <= addend < 2**(bits - 1):
                    errors.append(f"{relsec.name}: addend is outside int{bits}")
                    continue
                if typ in (ABS32, REL32, ABS64):
                    struct.pack_into("<q" if typ == ABS64 else "<i", target, patch, addend)
                else:
                    records.extend(RELOCATION.pack(addend & MAX_U32, 0, ADDEND, 0, 0))
                records.extend(RELOCATION.pack(patch, target_kind, typ, sym_index, 0))
        if errors:
            raise FormatError("unsupported ELF relocations:\n  " + "\n  ".join(errors))
        blobs: dict[int, bytes] = {
            TEXT: bytes(sections[TEXT].data),
            RODATA: bytes(sections[RODATA].data),
            DATA: bytes(sections[DATA].data),
            RELOCS: bytes(records),
            EXPORTS: _symbol_block(exports),
            IMPORTS: _symbol_block(imports),
            META: json.dumps(meta, ensure_ascii=False, sort_keys=True,
                             separators=(",", ":")).encode("utf-8"),
        }
        alignments = {kind: sec.alignment for kind, sec in sections.items()}
        alignments.update({RELOCS: 4, EXPORTS: 4, IMPORTS: 4, META: 1})
        body = bytearray(HEADER.size + 8 * SECTION.size)
        entries: list[bytes] = []
        for kind in range(1, 9):
            alignment = alignments[kind]
            size = sections[BSS].bss_size if kind == BSS else len(blobs[kind])
            if kind == BSS or size == 0:
                offset = 0
            else:
                offset = _align(len(body), alignment)
                body.extend(bytes(offset - len(body)))
                body.extend(blobs[kind])
            entries.append(SECTION.pack(kind, alignment.bit_length() - 1, 0, offset, size, 0))
        total_size = len(body) + 128
        if total_size > MAX_U32:
            raise FormatError("OneNB file exceeds uint32 size")
        build_time = int(time.time()) if timestamp is None else timestamp
        if not 0 <= build_time <= MAX_U32:
            raise FormatError("build timestamp is outside uint32")
        header = HEADER.pack(MAGIC, 1, arch_id, ABI_VERSION, flags, exports[0][1], total_size,
                             ram, 0, 0, ident.bytes, build_time, 0, 0, 0, 0)
        crc = zlib.crc32(header[:60]) & MAX_U32
        body[:HEADER.size] = header[:60] + struct.pack("<I", crc)
        body[HEADER.size:HEADER.size + 8 * SECTION.size] = b"".join(entries)
        digest = hashlib.sha256(body).digest()
        if sign_key is None:
            signature = bytes(64)
        else:
            from onepkg_sign import sign_bytes
            signature = sign_bytes(sign_key, digest)
        body.extend(digest.hex().encode("ascii") + signature)
    _atomic_write(output, body)
