"""OneStore application and native library packaging commands."""

from __future__ import annotations

import argparse
import subprocess
import tempfile
from pathlib import Path

from onepkg_format import FormatError, pack_app, read_json, validate_manifest


def _symbols(values: list[str]) -> list[str]:
    return [symbol.strip() for value in values for symbol in value.split(",") if symbol.strip()]


def _compiler(arch: str, configured: list[str], multi: bool) -> str:
    defaults = {
        "xtensa": "xtensa-esp32s3-elf-gcc",
        "riscv32": "riscv32-esp-elf-gcc",
        "x86_64": "x86_64-linux-gnu-gcc",
    }
    for entry in configured:
        if "=" in entry:
            name, compiler = entry.split("=", 1)
            if name == arch:
                return compiler
        elif not multi:
            return entry
    if configured and not multi and len(configured) > 1:
        raise FormatError("specify at most one compiler per architecture")
    return defaults[arch]


def _build(args: argparse.Namespace) -> None:
    from onepkg_native import pack_lib
    arches = list(dict.fromkeys(args.arch))
    if not arches:
        raise FormatError("build requires at least one --arch")
    with tempfile.TemporaryDirectory(prefix="onepkg-") as directory:
        for arch in arches:
            compiler = _compiler(arch, args.cc, len(arches) > 1)
            obj = Path(directory) / f"{arch}.o"
            command = [compiler, "-O2", "-ffreestanding", "-fPIC",
                       "-ffunction-sections", "-fdata-sections",
                       "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                       "-fno-stack-protector", "-c", str(args.source), "-o", str(obj)]
            for include in args.include:
                command.extend(("-I", str(include)))
            result = subprocess.run(command, check=False, capture_output=True, text=True)
            if result.returncode:
                raise FormatError(f"compiler failed for {arch}:\n{result.stderr.strip()}")
            destination = args.out / arch / f"{args.source.stem}.onenb"
            pack_lib(obj, destination, arch, args.meta, _symbols(args.export),
                     _symbols(args.imports), sign_key=args.sign_key)
            print(destination)


def _image(args: argparse.Namespace) -> None:
    from PIL import Image
    try:
        width, height = (int(value) for value in args.size.lower().split("x"))
    except ValueError as exc:
        raise FormatError("image size must be WIDTHxHEIGHT") from exc
    if (width, height) not in ((32, 32), (64, 64), (320, 240)):
        raise FormatError("image size must be 32x32, 64x64, or 320x240")
    with Image.open(args.input) as source:
        image = source.convert("RGB").resize((width, height), Image.Resampling.LANCZOS)
        pixels = bytearray()
        for red, green, blue in image.getdata():
            value = ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)
            pixels.extend((value & 0xFF, value >> 8))
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(pixels)


def _native_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--meta", type=Path, required=True)
    parser.add_argument("--export", action="append", default=[])
    parser.add_argument("--import", dest="imports", action="append", default=[])
    parser.add_argument("--sign-key", type=Path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    validate = sub.add_parser("validate", help="validate a developer manifest")
    validate.add_argument("manifest", type=Path)
    app = sub.add_parser("pack-app", help="package an application directory")
    app.add_argument("directory", type=Path)
    app.add_argument("--out", type=Path, required=True)
    lib = sub.add_parser("pack-lib", help="convert an ELF object to OneNB")
    lib.add_argument("object", type=Path)
    lib.add_argument("--arch", choices=("xtensa", "riscv32", "x86_64"), required=True)
    lib.add_argument("--out", type=Path, required=True)
    _native_options(lib)
    build = sub.add_parser("build", help="compile and package a native library")
    build.add_argument("source", type=Path)
    build.add_argument("--arch", choices=("xtensa", "riscv32", "x86_64"),
                       action="append", required=True)
    build.add_argument("--cc", action="append", default=[], help="compiler or ARCH=compiler")
    build.add_argument("-I", "--include", type=Path, action="append", default=[])
    build.add_argument("--out", type=Path, required=True, help="output directory")
    _native_options(build)
    image = sub.add_parser("img2bin", help="convert an image to little-endian RGB565")
    image.add_argument("input", type=Path)
    image.add_argument("--size", default="32x32")
    image.add_argument("--out", type=Path, required=True)
    server = sub.add_parser("serve", help="generate and serve a development repository")
    server.add_argument("--root", type=Path, default=Path("apps"))
    server.add_argument("--output", type=Path, default=Path("repo"))
    server.add_argument("--host", default="127.0.0.1")
    server.add_argument("--port", type=int, default=8000)
    server.add_argument("--sign-key", type=Path)
    server.add_argument("--verified-publishers", type=Path)
    args = parser.parse_args()
    try:
        if args.command == "validate":
            path = args.manifest / "manifest.json" if args.manifest.is_dir() else args.manifest
            validate_manifest(read_json(path))
            print("Manifest is valid.")
        elif args.command == "pack-app":
            size = pack_app(args.directory, args.out)
            print(f"Created {args.out} ({size} bytes).")
        elif args.command == "pack-lib":
            from onepkg_native import pack_lib
            pack_lib(args.object, args.out, args.arch, args.meta,
                     _symbols(args.export), _symbols(args.imports), sign_key=args.sign_key)
            print(f"Created {args.out}.")
        elif args.command == "build":
            _build(args)
        elif args.command == "img2bin":
            _image(args)
            print(f"Created {args.out}.")
        elif args.command == "serve":
            from repo_server import serve
            serve(args.root, args.output, args.host, args.port,
                  sign_key=args.sign_key, verified_publishers=args.verified_publishers)
    except (FormatError, OSError, subprocess.SubprocessError) as exc:
        parser.exit(1, f"error: {exc}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
