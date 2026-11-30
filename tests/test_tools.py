import copy
import hashlib
import http.server
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import zlib
from pathlib import Path
from functools import partial
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from elftools.elf.elffile import ELFFile
from PIL import Image

from onepkg_format import FormatError, pack_app, read_package, validate_manifest
from onepkg_native import HEADER, RELOCATION, SECTION, pack_lib
from repo_server import build_repo


class X86ElfCompiler(unittest.TestCase):
    def _compile_x86(self, source: bytes, obj: Path, language: str) -> None:
        flags = ["-x", language, "-fPIC", "-fcf-protection=none",
                 "-ffunction-sections", "-fdata-sections",
                 "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
                 "-fno-stack-protector", "-c"]
        compiler = os.environ.get("ONESTORE_X86_ELF_CC")
        if os.name == "nt" and not compiler:
            with tempfile.TemporaryDirectory(prefix="onestore-x86-") as directory:
                scratch_path = Path(directory) / "native.o"
                for header in ("onenb.h", "os_pal.h", "os_store.h"):
                    shutil.copyfile(ROOT / "core" / "include" / header, Path(directory) / header)
                command = ["wsl.exe"]
                if os.environ.get("ONESTORE_WSL_DISTRO"):
                    command.extend(["-d", os.environ["ONESTORE_WSL_DISTRO"]])
                command.extend(["--cd", directory, "--", "gcc",
                                *flags, "-I", ".", "-o", scratch_path.name, "-"])
                compiled = subprocess.run(command, input=source, capture_output=True,
                                          check=False, timeout=30)
                self.assertEqual(compiled.returncode, 0,
                                 compiled.stderr.decode(errors="replace"))
                os.replace(scratch_path, obj)
        else:
            command = [compiler or "cc",
                       *shlex.split(os.environ.get("ONESTORE_X86_ELF_CC_ARGS", "")),
                       *flags, "-I", str(ROOT / "core" / "include"), "-o", str(obj), "-"]
            compiled = subprocess.run(command, input=source, capture_output=True,
                                      check=False, timeout=30)
            self.assertEqual(compiled.returncode, 0, compiled.stderr.decode(errors="replace"))


class PackageTests(X86ElfCompiler):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.base = Path(self.temporary.name)
        self.root = self.base / "apps"
        self.app = self.root / "demo"
        self.app.mkdir(parents=True)
        self.manifest = {
            "id": "demo", "name": "Demo", "version": "1.2.3", "build": 1,
            "category": "tools", "type": "app", "summary": "你好",
            "description": "Test app", "publisher": {"id": "publisher"},
            "size": 0, "min_sdk": "1.0.0", "arch": ["xtensa", "riscv32", "x86_64"],
            "permissions": [], "created": 1, "updated": 2,
            "assets": {"icon": "icon.bin"},
            "future": {"nested": ["ignored"]},
        }
        self._write_manifest()
        (self.app / "app.lua").write_bytes(b"return {}\n")
        (self.app / "icon.bin").write_bytes(bytes(2048))

    def tearDown(self):
        self.temporary.cleanup()

    def _write_manifest(self):
        (self.app / "manifest.json").write_text(
            json.dumps(self.manifest, ensure_ascii=False), encoding="utf-8"
        )

    def test_strict_manifest_validation(self):
        validate_manifest(self.manifest)
        for field in ("id", "description", "min_sdk", "permissions", "updated"):
            invalid = copy.deepcopy(self.manifest)
            del invalid[field]
            with self.subTest(field=field), self.assertRaises(FormatError):
                validate_manifest(invalid)
        for field, value in (("category", "missing"), ("type", "other"),
                             ("summary", "温" * 31), ("version", "1.02.3"),
                             ("id", "../escape"), ("id", "CON.txt"),
                             ("id", "demo."), ("build", True)):
            invalid = copy.deepcopy(self.manifest)
            invalid[field] = value
            with self.subTest(field=field), self.assertRaises(FormatError):
                validate_manifest(invalid)
        for path in ("assets/name?.bin", "assets/LPT1.bin", "assets/trailing."):
            invalid = copy.deepcopy(self.manifest)
            invalid["assets"]["icon"] = path
            with self.subTest(path=path), self.assertRaises(FormatError):
                validate_manifest(invalid)
        invalid = copy.deepcopy(self.manifest)
        invalid["publisher"]["verified"] = True
        with self.assertRaisesRegex(FormatError, "reserved"):
            validate_manifest(invalid)

    def test_package_roundtrip_and_corruption(self):
        package = self.base / "demo.onepkg"
        size = pack_app(self.app, package)
        entries = list(read_package(package))
        self.assertEqual(size, package.stat().st_size)
        self.assertEqual([name for name, _ in entries], ["manifest.json", "app.lua", "icon.bin"])
        self.assertEqual(entries[1][1], b"return {}\n")
        self.assertNotIn("verified", json.loads(entries[0][1])["publisher"])
        package.write_bytes(package.read_bytes() + b"x")
        with self.assertRaises(FormatError):
            list(read_package(package))

    def test_windows_atomic_replace_with_open_readers(self):
        if os.name != "nt":
            self.skipTest("Windows file sharing semantics")

        def replace_after_reader_closes(target, operation):
            held = target.open("rb")
            original_replace = os.replace
            blocked = False

            def observe_replace(source, destination):
                nonlocal blocked
                try:
                    return original_replace(source, destination)
                except PermissionError:
                    if Path(destination) == target and not blocked:
                        blocked = True
                        held.close()
                    raise

            try:
                with mock.patch("os.replace", side_effect=observe_replace):
                    operation()
            finally:
                held.close()
            self.assertTrue(blocked)

        package = self.base / "reader.onepkg"
        pack_app(self.app, package)
        self.manifest["version"] = "1.2.4"
        self._write_manifest()
        replace_after_reader_closes(package, lambda: pack_app(self.app, package))
        self.assertEqual(json.loads(dict(read_package(package))["manifest.json"])["version"],
                         "1.2.4")

        repo = self.base / "reader-repo"
        build_repo(self.root, repo)
        self.manifest["version"] = "1.2.5"
        self._write_manifest()
        index = repo / "index.json"
        replace_after_reader_closes(index, lambda: build_repo(self.root, repo))
        self.assertEqual(json.loads(index.read_bytes())["apps"][0]["version"], "1.2.5")

        previous = package.read_bytes()
        entries = set(self.base.iterdir())
        with package.open("rb"), self.assertRaises(PermissionError):
            pack_app(self.app, package)
        self.assertEqual(package.read_bytes(), previous)
        self.assertEqual(set(self.base.iterdir()), entries)

    def test_server_signed_metadata_binds_package(self):
        key = Ed25519PrivateKey.generate()
        key_path = self.base / "private.pem"
        key_path.write_bytes(key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption()
        ))
        allowlist = self.base / "publishers.json"
        allowlist.write_text('{"publishers":["publisher"]}', encoding="utf-8")
        repo = self.base / "repo"
        self.assertEqual(build_repo(self.root, repo, sign_key=key_path,
                                    verified_publishers=allowlist), 1)
        index_bytes = (repo / "index.json").read_bytes()
        detail_bytes = (repo / "apps" / "demo" / "detail.json").read_bytes()
        key.public_key().verify((repo / "index.json.sig").read_bytes(), index_bytes)
        key.public_key().verify((repo / "apps" / "demo" / "detail.json.sig").read_bytes(),
                                detail_bytes)
        index = json.loads(index_bytes)
        detail = json.loads(detail_bytes)
        self.assertTrue(index["apps"][0]["publisher"]["verified"])
        self.assertTrue(detail["publisher"]["verified"])
        package = repo / "apps" / "demo" / "demo.onepkg"
        self.assertEqual(detail["package_sha256"], hashlib.sha256(package.read_bytes()).hexdigest())
        self.assertEqual(detail["size"], package.stat().st_size)
        self.assertNotIn("verified", json.loads(dict(read_package(package))["manifest.json"])["publisher"])

    def test_unsigned_server_cannot_assert_verified(self):
        allowlist = self.base / "publishers.json"
        allowlist.write_text('{"publishers":["publisher"]}', encoding="utf-8")
        with self.assertRaisesRegex(FormatError, "signing key"):
            build_repo(self.root, self.base / "repo", verified_publishers=allowlist)
        build_repo(self.root, self.base / "repo")
        detail = json.loads((self.base / "repo" / "apps" / "demo" / "detail.json").read_text())
        self.assertFalse(detail["publisher"]["verified"])

    def test_rgb565_conversion(self):
        source = self.base / "red.png"
        output = self.base / "red.bin"
        Image.new("RGB", (1, 1), (255, 0, 0)).save(source)
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools" / "onepkg_cli.py"), "img2bin",
             str(source), "--size", "32x32", "--out", str(output)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(output.read_bytes(), b"\x00\xf8" * 1024)

    def test_core_install_update_and_bad_package(self):
        executable = os.environ.get("ONESTORE_INTEGRATION_EXE")
        if not executable:
            self.skipTest("set ONESTORE_INTEGRATION_EXE to the built C integration harness")
        repo = self.base / "repo"
        simroot = self.base / "simroot"
        (self.app / "assets").mkdir()
        (self.app / "assets" / "温度.lua").write_text("return 25\n", encoding="utf-8")
        build_repo(self.root, repo)
        handler = partial(http.server.SimpleHTTPRequestHandler, directory=str(repo))
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            url = f"http://127.0.0.1:{server.server_port}"

            def invoke(command, ident="demo"):
                return subprocess.run([executable, str(simroot), url, command, ident],
                                      capture_output=True, text=True, check=False)

            try:
                first = invoke("install")
                self.assertEqual(first.returncode, 0, first.stderr)
                installed = simroot / "store" / "apps" / "demo"
                self.assertEqual((installed / "app.lua").read_bytes(), b"return {}\n")
                self.assertEqual((installed / "assets" / "温度.lua").read_text(
                    encoding="utf-8"), "return 25\n")
                (installed / "data" / "save.bin").write_bytes(b"persist")
                if os.name == "nt":
                    self.manifest["id"] = "Demo"
                    self._write_manifest()
                    build_repo(self.root, repo)
                    collision = invoke("install", "Demo")
                    self.assertEqual(collision.returncode, 24, collision.stderr)
                    self.assertEqual((installed / "data" / "save.bin").read_bytes(), b"persist")
                    self.manifest["id"] = "demo"
                self.manifest["version"] = "1.2.4"
                self.manifest["updated"] = 3
                self._write_manifest()
                (self.app / "app.lua").write_bytes(b"return {updated=true}\n")
                build_repo(self.root, repo)
                update = invoke("install")
                self.assertEqual(update.returncode, 0, update.stderr)
                self.assertEqual((installed / "app.lua").read_bytes(), b"return {updated=true}\n")
                self.assertEqual((installed / "data" / "save.bin").read_bytes(), b"persist")
                package = repo / "apps" / "demo" / "demo.onepkg"
                tampered = bytearray(package.read_bytes())
                offset = tampered.find(b"return {updated=true}")
                self.assertGreaterEqual(offset, 0)
                tampered[offset] ^= 1
                package.write_bytes(tampered)
                rejected = invoke("install")
                self.assertEqual(rejected.returncode, 16, rejected.stderr)
                self.assertEqual((installed / "app.lua").read_bytes(), b"return {updated=true}\n")
                self.assertEqual((installed / "data" / "save.bin").read_bytes(), b"persist")
                removed = invoke("uninstall")
                self.assertEqual(removed.returncode, 0, removed.stderr)
                self.assertFalse(installed.exists())
            finally:
                server.shutdown()
                worker.join()

    def test_signed_large_detail_concurrency_and_tampering(self):
        executable = os.environ["ONESTORE_INTEGRATION_EXE"]
        self.manifest["future"] = {"padding": "x" * 30000}
        self._write_manifest()
        key = Ed25519PrivateKey.generate()
        private_key = self.base / "private.pem"
        private_key.write_bytes(key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption()
        ))
        public_key = self.base / "public.bin"
        public_key.write_bytes(key.public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw
        ))
        for index in range(49):
            ident = f"other-{index:02}"
            app = self.root / ident
            app.mkdir()
            manifest = copy.deepcopy(self.manifest)
            manifest["id"] = ident
            manifest["future"] = {"nested": ["ignored"]}
            (app / "manifest.json").write_text(
                json.dumps(manifest, ensure_ascii=False), encoding="utf-8"
            )
            (app / "app.lua").write_bytes(b"return {}\n")
            (app / "icon.bin").write_bytes(bytes(2048))
        repo = self.base / "signed-repo"
        simroot = self.base / "signed-simroot"
        build_repo(self.root, repo, sign_key=private_key)

        class SlowDetails(http.server.SimpleHTTPRequestHandler):
            def do_GET(self):
                if self.path.endswith("/detail.json"):
                    time.sleep(0.15)
                super().do_GET()

        handler = partial(SlowDetails, directory=str(repo))
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            url = f"http://127.0.0.1:{server.server_port}"

            def invoke(command):
                return subprocess.run(
                    [executable, str(simroot), url, command, "demo", str(public_key)],
                    capture_output=True, text=True, check=False,
                )

            try:
                concurrent = invoke("detail-pair")
                self.assertEqual(concurrent.returncode, 0, concurrent.stderr)
                installed = invoke("install-measure")
                self.assertEqual(installed.returncode, 0, installed.stderr)
                metrics = next(line for line in installed.stderr.splitlines()
                               if line.startswith("pal-peak="))
                peak, live = (int(field.split("=")[1]) for field in metrics.split())
                self.assertLessEqual(peak, 40 * 1024, installed.stderr)
                self.assertEqual(live, 0, installed.stderr)
                print(f"50-app signed install peak PAL allocations: {peak} bytes")
                installed_dir = simroot / "store" / "apps" / "demo"
                self.assertEqual((installed_dir / "app.lua").read_bytes(), b"return {}\n")
                saved_data = installed_dir / "data" / "save.bin"
                saved_data.write_bytes(b"persist")
                paths = (repo / "apps" / "demo" / "detail.json",
                         simroot / "store" / "cache" / "detail" / "demo.json")
                for path in paths:
                    original = path.read_bytes()
                    changed = original.replace(b'"name":"Demo"', b'"name":"Evil"', 1)
                    self.assertNotEqual(changed, original)
                    path.write_bytes(changed)
                rejected = invoke("install")
                self.assertEqual(rejected.returncode, 17, rejected.stderr)
                self.assertEqual(saved_data.read_bytes(), b"persist")
            finally:
                server.shutdown()
                worker.join()

    def test_simulator_store_to_lua_and_uninstall(self):
        executable = os.environ.get("ONESTORE_SIM_INTEGRATION_EXE")
        if not executable:
            self.skipTest("set ONESTORE_SIM_INTEGRATION_EXE to the simulator harness")
        example_root = self.base / "examples"
        shutil.copytree(ROOT / "apps" / "demo-hello", example_root / "demo-hello")
        manifest_path = example_root / "demo-hello" / "manifest.json"
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["whats_new"] += "\x1b[2J"
        manifest["permissions"] = ["net", "gpio", "i2c", "task"] + [
            f"perm_{i}" for i in range(1, 13)
        ]
        manifest["deps"] = [{
            "uuid": f"f24beac4-7f6b-4b13-8799-6ec222550f7{i}",
            "id": "thermometer" if i == 0 else f"component_{i}",
            "version": "^1.0.0", "optional": True
        } for i in range(8)]
        manifest_path.write_text(json.dumps(manifest, ensure_ascii=False), encoding="utf-8")
        app_path = example_root / "demo-hello" / "app.lua"
        app_path.write_text("local native = require('counter')\n"
                            "assert(native.triple(7) == 21)\n" +
                            app_path.read_text(encoding="utf-8"), encoding="utf-8")
        obj = self.base / "native.o"
        native_meta = self.base / "native.json"
        metadata = json.loads((ROOT / "tests" / "fixtures" / "native_meta.json").read_text(
            encoding="utf-8"))
        metadata["permissions"] = ["gpio", "task"]
        metadata["provides_lua"] = ["counter.triple"]
        native_meta.write_text(json.dumps(metadata), encoding="utf-8")
        self._compile_x86((ROOT / "tests" / "fixtures" / "native_runtime.c").read_bytes(),
                          obj, "c")
        private_key = Ed25519PrivateKey.generate()
        key_path = self.base / "native-private.pem"
        public_path = self.base / "native-public.raw"
        key_path.write_bytes(private_key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        ))
        public_path.write_bytes(private_key.public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw,
        ))
        pack_lib(obj, example_root / "demo-hello" / "libs" / "x86_64" / "counter.onenb",
                 "x86_64", native_meta, ["esnb_on_unload"], [], sign_key=key_path, timestamp=0)
        repo = self.base / "sim-repo"
        build_repo(example_root, repo)
        handler = partial(http.server.SimpleHTTPRequestHandler, directory=str(repo))
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                url = f"http://127.0.0.1:{server.server_port}"
                result = subprocess.run(
                    [executable, str(self.base / "sim-data"), url, str(public_path)],
                    capture_output=True, text=True, check=False, timeout=30
                )
                self.assertEqual(result.returncode, 0, result.stderr)
            finally:
                server.shutdown()
                worker.join()

    def test_interrupted_install_recovers_user_data(self):
        executable = os.environ.get("ONESTORE_INTEGRATION_EXE")
        if not executable:
            self.skipTest("set ONESTORE_INTEGRATION_EXE to the built C integration harness")
        repo = self.base / "recovery-repo"
        handler = partial(http.server.SimpleHTTPRequestHandler, directory=str(repo))
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            url = f"http://127.0.0.1:{server.server_port}"
            try:
                for phase, recovery_crash, expected in (
                    ("backup", None, b"return {old=true}\n"),
                    ("install", None, b"return {old=true}\n"),
                    ("install", "rollback", b"return {old=true}\n"),
                    ("install", "restore", b"return {old=true}\n"),
                    ("data", None, b"return {new=true}\n"),
                    ("data", "cleanup", b"return {new=true}\n"),
                    ("cleanup", None, b"return {new=true}\n"),
                    ("journal", None, b"return {old=true}\n"),
                    ("temporary", None, b"return {old=true}\n"),
                ):
                    with self.subTest(phase=phase, recovery_crash=recovery_crash):
                        simroot = self.base / f"recover-{phase}-{recovery_crash}"

                        def invoke(command):
                            return subprocess.run(
                                [executable, str(simroot), url, command, "demo"],
                                capture_output=True, text=True, check=False, timeout=30
                            )

                        self.manifest["version"] = "1.0.0"
                        self._write_manifest()
                        (self.app / "app.lua").write_bytes(b"return {old=true}\n")
                        build_repo(self.root, repo)
                        first = invoke("install")
                        self.assertEqual(first.returncode, 0, first.stderr)
                        installed = simroot / "store" / "apps" / "demo"
                        (installed / "data" / "save.bin").write_bytes(b"important")
                        self.manifest["version"] = "1.0.1"
                        self._write_manifest()
                        (self.app / "app.lua").write_bytes(b"return {new=true}\n")
                        build_repo(self.root, repo)
                        interrupted = invoke(f"crash-{phase}")
                        self.assertEqual(interrupted.returncode, 77, interrupted.stderr)
                        if recovery_crash:
                            interrupted_recovery = invoke(f"recover-crash-{recovery_crash}")
                            self.assertEqual(interrupted_recovery.returncode, 77,
                                             interrupted_recovery.stderr)
                        recovered = invoke("recover")
                        self.assertEqual(recovered.returncode, 0, recovered.stderr)
                        self.assertEqual((installed / "app.lua").read_bytes(), expected)
                        self.assertEqual((installed / "data" / "save.bin").read_bytes(),
                                         b"important")
                        self.assertFalse((simroot / "store" / "backup" / "demo").exists())
                        self.assertFalse((simroot / "store" / "transactions" /
                                          "demo.txn").exists())
            finally:
                server.shutdown()
                worker.join()

    def test_interrupted_first_install_and_storage_error(self):
        executable = os.environ.get("ONESTORE_INTEGRATION_EXE")
        if not executable:
            self.skipTest("set ONESTORE_INTEGRATION_EXE to the built C integration harness")
        repo = self.base / "first-install-repo"
        build_repo(self.root, repo)
        handler = partial(http.server.SimpleHTTPRequestHandler, directory=str(repo))
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            url = f"http://127.0.0.1:{server.server_port}"
            try:
                for phase in ("temporary", "journal", "install"):
                    with self.subTest(phase=phase):
                        simroot = self.base / f"first-{phase}"

                        def invoke(command):
                            return subprocess.run(
                                [executable, str(simroot), url, command, "demo"],
                                capture_output=True, text=True, check=False, timeout=30
                            )

                        interrupted = invoke(f"crash-{phase}")
                        self.assertEqual(interrupted.returncode, 77, interrupted.stderr)
                        recovered = invoke("recover")
                        self.assertEqual(recovered.returncode, 0, recovered.stderr)
                        installed = simroot / "store" / "apps" / "demo"
                        self.assertEqual(installed.exists(), phase == "install")
                        if phase == "install":
                            self.assertEqual((installed / "app.lua").read_bytes(), b"return {}\n")
                            self.assertTrue((installed / "data").is_dir())
                        retried = invoke("install")
                        self.assertEqual(retried.returncode, 0, retried.stderr)

                simroot = self.base / "failed-data-move"

                def invoke(command):
                    return subprocess.run(
                        [executable, str(simroot), url, command, "demo"],
                        capture_output=True, text=True, check=False, timeout=30
                    )

                self.assertEqual(invoke("install").returncode, 0)
                installed = simroot / "store" / "apps" / "demo"
                (installed / "data" / "save.bin").write_bytes(b"important")
                (self.app / "app.lua").write_bytes(b"return {new=true}\n")
                self.manifest["version"] = "1.2.4"
                self._write_manifest()
                build_repo(self.root, repo)
                failed = invoke("crash-fail-data")
                self.assertEqual(failed.returncode, 14, failed.stderr)
                self.assertEqual((installed / "app.lua").read_bytes(), b"return {}\n")
                self.assertEqual((installed / "data" / "save.bin").read_bytes(), b"important")
                self.assertFalse((simroot / "store" / "transactions" / "demo.txn").exists())
            finally:
                server.shutdown()
                worker.join()

    def test_corrupt_or_missing_journal_preserves_backup(self):
        executable = os.environ.get("ONESTORE_INTEGRATION_EXE")
        if not executable:
            self.skipTest("set ONESTORE_INTEGRATION_EXE to the built C integration harness")
        simroot = self.base / "corrupt-journal"
        backup = simroot / "store" / "backup" / "demo" / "data"
        backup.mkdir(parents=True)
        (backup / "save.bin").write_bytes(b"important")
        transactions = simroot / "store" / "transactions"
        transactions.mkdir()
        journal = transactions / "demo.txn"
        journal.write_bytes(b"corrupt")

        def recover():
            return subprocess.run(
                [executable, str(simroot), "http://127.0.0.1:1", "recover", "demo"],
                capture_output=True, text=True, check=False, timeout=30
            )

        rejected = recover()
        self.assertEqual(rejected.returncode, 15, rejected.stderr)
        self.assertEqual((backup / "save.bin").read_bytes(), b"important")
        self.assertEqual(journal.read_bytes(), b"corrupt")
        journal.unlink()
        orphan = recover()
        self.assertEqual(orphan.returncode, 14, orphan.stderr)
        self.assertEqual((backup / "save.bin").read_bytes(), b"important")

    def test_simulator_unicode_storage_root(self):
        executable = os.environ.get("ONESTORE_SIM_EXE")
        if not executable:
            self.skipTest("set ONESTORE_SIM_EXE to the simulator executable")
        simroot = self.base / "温度-🛠"
        environment = os.environ.copy()
        environment["SDL_VIDEODRIVER"] = "dummy"
        process = subprocess.Popen(
            [executable, "--allow-unsigned", "--allow-unsigned-native",
             "--native-pool", "8192", "--offline", "--root", str(simroot)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment
        )
        try:
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and process.poll() is None:
                if (simroot / "store" / "apps").is_dir():
                    break
                time.sleep(0.05)
            self.assertTrue((simroot / "store" / "apps").is_dir())
        finally:
            if process.poll() is None:
                process.terminate()
            process.communicate(timeout=10)

    def test_simulator_rejects_bad_native_configuration(self):
        executable = os.environ.get("ONESTORE_SIM_EXE")
        if not executable:
            self.skipTest("set ONESTORE_SIM_EXE to the simulator executable")
        for options in (["--native-pool", "-1"],
                        ["--native-pool", "999999999999999999999999999"],
                        ["--native-key", str(self.base / "missing.key")]):
            with self.subTest(options=options):
                result = subprocess.run(
                    [executable, "--allow-unsigned", *options],
                    capture_output=True, text=True, check=False, timeout=10,
                )
                self.assertEqual(result.returncode, 2, result.stderr)


class NativeTests(X86ElfCompiler):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.base = Path(self.temporary.name)

    def tearDown(self):
        self.temporary.cleanup()

    def _verify_native(self, arch, data, public_key=None):
        executable = os.environ.get(
            "ONESTORE_NATIVE_VERIFY_EXE",
            str(ROOT / "build" / ("onenb_verify_file.exe" if os.name == "nt"
                                  else "onenb_verify_file")),
        )
        command = [executable, arch]
        if public_key is not None:
            command.append(public_key.hex())
        return subprocess.run(command, input=data, capture_output=True, check=False)

    def test_x86_elf_pack_map_and_call(self):
        obj = self.base / "roundtrip.o"
        output = self.base / "roundtrip.onenb"
        source = (ROOT / "tests" / "fixtures" / "native_roundtrip.c").read_bytes()
        self._compile_x86(source, obj, "c")
        pack_lib(obj, output, "x86_64", ROOT / "tests" / "fixtures" / "native_meta.json",
                 ["esnb_add"], [], timestamp=0)
        executable = os.environ.get(
            "ONESTORE_NATIVE_VERIFY_EXE",
            str(ROOT / "build" / ("onenb_verify_file.exe" if os.name == "nt"
                                  else "onenb_verify_file")),
        )
        result = subprocess.run([executable, "x86_64", "--call"], input=output.read_bytes(),
                                capture_output=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
        private_key = Ed25519PrivateKey.generate()
        key_path = self.base / "roundtrip.pem"
        key_path.write_bytes(private_key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        ))
        public_key = private_key.public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw,
        )
        pack_lib(obj, output, "x86_64", ROOT / "tests" / "fixtures" / "native_meta.json",
                 ["esnb_add"], [], sign_key=key_path, timestamp=0)
        signed = output.read_bytes()
        command = [executable, "x86_64", public_key.hex(), "--call"]
        result = subprocess.run(command, input=signed, capture_output=True, check=False)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
        tampered = bytearray(signed)
        tampered[-1] ^= 1
        result = subprocess.run(command, input=bytes(tampered), capture_output=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"result=-17", result.stderr)

    def test_rejects_signed_x86_absolute_relocation(self):
        obj = self.base / "signed-relocation.o"
        source = (ROOT / "tests" / "fixtures" / "native_signed_reloc.S").read_bytes()
        self._compile_x86(source, obj, "assembler")
        with self.assertRaisesRegex(FormatError, "ELF relocation type 11"):
            pack_lib(obj, self.base / "signed-relocation.onenb", "x86_64",
                     ROOT / "tests" / "fixtures" / "native_meta.json", [], [], timestamp=0)

    def test_x86_elf_external_import_and_data(self):
        obj = self.base / "import.o"
        output = self.base / "import.onenb"
        meta = self.base / "import.json"
        metadata = json.loads((ROOT / "tests" / "fixtures" / "native_meta.json").read_text())
        metadata["permissions"] = ["gpio"]
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        source = (ROOT / "tests" / "fixtures" / "native_import.c").read_bytes()
        self._compile_x86(source, obj, "c")
        pack_lib(obj, output, "x86_64", meta, ["esnb_add"], ["es_gpio_read"], timestamp=0)
        executable = os.environ.get(
            "ONESTORE_NATIVE_VERIFY_EXE",
            str(ROOT / "build" / ("onenb_verify_file.exe" if os.name == "nt"
                                  else "onenb_verify_file")),
        )
        result = subprocess.run([executable, "x86_64", "--import-call"],
                                input=output.read_bytes(), capture_output=True,
                                check=False, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def test_x86_elf_loader_lifecycle_and_retry(self):
        obj = self.base / "lifecycle.o"
        output = self.base / "lifecycle.onenb"
        meta = self.base / "lifecycle.json"
        metadata = json.loads((ROOT / "tests" / "fixtures" / "native_meta.json").read_text(
            encoding="utf-8"))
        metadata["permissions"] = ["mem_8k", "gpio", "timer", "task"]
        metadata["provides_lua"] = ["probe.run"]
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        source = (ROOT / "tests" / "fixtures" / "native_lifecycle.c").read_bytes()
        self._compile_x86(source, obj, "c")
        pack_lib(obj, output, "x86_64", meta,
                 ["esnb_on_unload", "esnb_value"], ["es_gpio_read"], timestamp=0)
        variant = self.base / "variant.onenb"
        metadata["future"] = "different content"
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        pack_lib(obj, variant, "x86_64", meta,
                 ["esnb_on_unload", "esnb_value"], ["es_gpio_read"], timestamp=0)
        executable = os.environ.get(
            "ONESTORE_NATIVE_LOADER_EXE",
            str(ROOT / "build" / ("onenb_loader_test.exe" if os.name == "nt"
                                  else "onenb_loader_test")),
        )
        result = subprocess.run([executable, str(variant)], input=output.read_bytes(), capture_output=True,
                                check=False, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def test_x86_elf_lua_runtime_load_and_reload(self):
        obj = self.base / "runtime.o"
        output = self.base / "runtime.onenb"
        meta = self.base / "runtime.json"
        metadata = json.loads((ROOT / "tests" / "fixtures" / "native_meta.json").read_text(
            encoding="utf-8"))
        metadata["permissions"] = ["gpio", "task"]
        metadata["provides_lua"] = ["counter.triple"]
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        source = (ROOT / "tests" / "fixtures" / "native_runtime.c").read_bytes()
        self._compile_x86(source, obj, "c")
        pack_lib(obj, output, "x86_64", meta, ["esnb_on_unload"], [], timestamp=0)
        variant = self.base / "runtime-variant.onenb"
        metadata["future"] = "different content"
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        pack_lib(obj, variant, "x86_64", meta, ["esnb_on_unload"], [], timestamp=0)
        executable = os.environ.get(
            "ONESTORE_NATIVE_RUNTIME_EXE",
            str(ROOT / "build" / ("onenb_runtime_test.exe" if os.name == "nt"
                                  else "onenb_runtime_test")),
        )
        result = subprocess.run([executable, str(self.base / "simroot"), str(variant)],
                                input=output.read_bytes(), capture_output=True,
                                check=False, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
        private_key = Ed25519PrivateKey.generate()
        key_path = self.base / "native-private.pem"
        public_path = self.base / "native-public.raw"
        key_path.write_bytes(private_key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        ))
        public_path.write_bytes(private_key.public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw,
        ))
        del metadata["future"]
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        pack_lib(obj, output, "x86_64", meta, ["esnb_on_unload"], [],
                 sign_key=key_path, timestamp=0)
        metadata["future"] = "different content"
        meta.write_text(json.dumps(metadata), encoding="utf-8")
        pack_lib(obj, variant, "x86_64", meta, ["esnb_on_unload"], [],
                 sign_key=key_path, timestamp=0)
        result = subprocess.run([executable, str(self.base / "signed-root"),
                                 str(variant), str(public_path)],
                                input=output.read_bytes(), capture_output=True,
                                check=False, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def test_x86_elf_lua_error_restores_context(self):
        obj = self.base / "lua-error.o"
        output = self.base / "lua-error.onenb"
        source = (ROOT / "tests" / "fixtures" / "native_lua_error.c").read_bytes()
        self._compile_x86(source, obj, "c")
        pack_lib(obj, output, "x86_64", ROOT / "tests" / "fixtures" / "native_meta.json",
                 ["esnb_lua"], [], timestamp=0)
        executable = os.environ.get(
            "ONESTORE_LUA_TEST_EXE",
            str(ROOT / "build" / ("lua_rt_test.exe" if os.name == "nt" else "lua_rt_test")),
        )
        result = subprocess.run([executable, "--native"], input=output.read_bytes(),
                                capture_output=True, check=False, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))

    def _compile_and_pack(self, arch, compiler):
        obj = self.base / f"{arch}.o"
        output = self.base / f"{arch}.onenb"
        result = subprocess.run(
            [compiler, "-fPIC", "-ffunction-sections", "-fdata-sections",
             "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
             "-I", str(ROOT / "core" / "include"), "-c",
             str(ROOT / "tests" / "fixtures" / "native_probe.c"), "-o", str(obj)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        pack_lib(obj, output, arch, ROOT / "tests" / "fixtures" / "native_meta.json",
                 [], [], timestamp=0)
        data = output.read_bytes()
        header = HEADER.unpack_from(data)
        self.assertEqual(header[6], len(data))
        self.assertEqual(zlib.crc32(data[:60]) & 0xFFFFFFFF, int.from_bytes(data[60:64], "little"))
        self.assertEqual(data[-128:-64], hashlib.sha256(data[:-128]).hexdigest().encode())
        self.assertEqual(data[-64:], bytes(64))
        verification = self._verify_native(arch, data)
        self.assertEqual(verification.returncode, 0, verification.stderr)
        verification = self._verify_native(arch, data, bytes(32))
        self.assertNotEqual(verification.returncode, 0)
        private_key = Ed25519PrivateKey.generate()
        key_path = self.base / f"{arch}.pem"
        key_path.write_bytes(private_key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        ))
        public_key = private_key.public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw,
        )
        pack_lib(obj, output, arch, ROOT / "tests" / "fixtures" / "native_meta.json",
                 [], [], sign_key=key_path, timestamp=0)
        signed = output.read_bytes()
        verification = self._verify_native(arch, signed, public_key)
        self.assertEqual(verification.returncode, 0, verification.stderr)
        tampered = bytearray(signed)
        tampered[-1] ^= 1
        verification = self._verify_native(arch, bytes(tampered), public_key)
        self.assertNotEqual(verification.returncode, 0)
        sections = [SECTION.unpack_from(data, 64 + i * SECTION.size) for i in range(8)]
        linker_name = Path(compiler).name.replace("-gcc", "-ld")
        linker = shutil.which(linker_name)
        self.assertIsNotNone(linker, f"{linker_name} must be on PATH")
        reference = self.base / f"{arch}-reference.elf"
        linked = subprocess.run(
            [linker, "--no-relax", "-Ttext=0x40000000", "--entry", "esnb_main",
             "-o", str(reference), str(obj)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(linked.returncode, 0, linked.stderr)
        with reference.open("rb") as stream:
            elf = ELFFile(stream)
            output_sections = [elf.get_section_by_name(name)
                               for name in (".text", ".rodata", ".data", ".bss")]
            addresses = [sec["sh_addr"] if sec is not None else 0 for sec in output_sections]
            expected_text = output_sections[0].data()[:sections[0][4]]
        executable = os.environ.get(
            "ONESTORE_NATIVE_RELOC_EXE",
            str(ROOT / "build" / ("onenb_reloc_file.exe" if os.name == "nt"
                                  else "onenb_reloc_file")),
        )
        relocated = subprocess.run(
            [executable, arch, *(hex(address) for address in addresses)],
            input=data, capture_output=True, check=False,
        )
        self.assertEqual(relocated.returncode, 0, relocated.stderr.decode(errors="replace"))
        self.assertEqual(relocated.stdout, expected_text)
        relocation = sections[4]
        relocations = data[relocation[3]:relocation[3] + relocation[4]]
        return [RELOCATION.unpack_from(relocations, i)[2]
                for i in range(0, len(relocations), RELOCATION.size)]

    def _compare_native_relocations(self, arch: str, compiler: str, source: str,
                                    exports: list[str], imports: list[str] | None = None,
                                    *, use_cli: bool = False,
                                    nonzero_plt_word: bool = False) -> None:
        obj = self.base / f"{arch}-runtime.o"
        packed = self.base / f"{arch}-runtime.onenb"
        script = self.base / f"{arch}-layout.ld"
        reference = self.base / f"{arch}-runtime.elf"
        compiled = subprocess.run(
            [compiler, "-O2", "-ffreestanding", "-fPIC", "-ffunction-sections",
             "-fdata-sections", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
             "-fno-stack-protector", "-I", str(ROOT / "core" / "include"), "-c",
             str(ROOT / "tests" / "fixtures" / source), "-o", str(obj)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        if nonzero_plt_word:
            with obj.open("rb") as stream:
                literal = ELFFile(stream).get_section_by_name(".literal.esnb_main")
                literal_offset = literal["sh_offset"]
            altered = bytearray(obj.read_bytes())
            altered[literal_offset:literal_offset + 4] = (8).to_bytes(4, "little")
            obj.write_bytes(altered)
        metadata = ROOT / "tests" / "fixtures" / "native_meta.json"
        if imports:
            meta = json.loads(metadata.read_text(encoding="utf-8"))
            meta["permissions"] = ["gpio"]
            metadata = self.base / f"{arch}-import-meta.json"
            metadata.write_text(json.dumps(meta), encoding="utf-8")
        if use_cli:
            output_dir = self.base / "cli-output"
            command = [
                sys.executable, str(ROOT / "tools" / "onepkg_cli.py"), "build",
                str(ROOT / "tests" / "fixtures" / source), "--arch", arch, "--cc", compiler,
                "--meta", str(metadata), "--out", str(output_dir),
                "-I", str(ROOT / "core" / "include"),
            ]
            for name in exports:
                command.extend(("--export", name))
            for name in imports or []:
                command.extend(("--import", name))
            built = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertEqual(built.returncode, 0, built.stderr)
            packed = output_dir / arch / f"{Path(source).stem}.onenb"
            self.assertTrue(packed.is_file(), built.stdout)
        else:
            pack_lib(obj, packed, arch, metadata, exports, imports or [], timestamp=0)
        data = packed.read_bytes()
        verified = self._verify_native(arch, data)
        self.assertEqual(verified.returncode, 0, verified.stderr)
        with obj.open("rb") as stream:
            input_sections = [
                section.name for section in ELFFile(stream).iter_sections()
                if section["sh_flags"] & 2 and
                (section.name == ".text" or section.name.startswith((".text.", ".literal")))
            ]
        if arch == "xtensa":
            input_sections.sort(key=lambda name: not name.startswith(".literal"))
        text_layout = " ".join(f"*({name})" for name in input_sections)
        script.write_text(
            "SECTIONS {\n"
            "  . = 0x40000000;\n"
            f"  .text : {{ {text_layout} }}\n"
            "  .rodata : { *(.rodata .rodata.* .srodata*) }\n"
            "  .data : { *(.data .data.* .sdata .sdata.*) }\n"
            "  .bss : { *(.bss .bss.* .sbss .sbss.*) }\n"
            "}\n"
            "es_gpio_read = 0x40001234;\n", encoding="ascii",
        )
        linker_name = Path(compiler).name.replace("-gcc", "-ld")
        linker = shutil.which(linker_name)
        self.assertIsNotNone(linker, f"{linker_name} must be on PATH")
        linked = subprocess.run(
            [linker, "--no-relax", "-T", str(script), "--entry", "esnb_main",
             "-o", str(reference), str(obj)],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(linked.returncode, 0, linked.stderr)
        with reference.open("rb") as stream:
            elf = ELFFile(stream)
            output_sections = [elf.get_section_by_name(name)
                               for name in (".text", ".rodata", ".data", ".bss")]
            addresses = [sec["sh_addr"] if sec is not None else 0 for sec in output_sections]
            expected_sections = b"".join(sec.data() for sec in output_sections[:3]
                                         if sec is not None)
        executable = os.environ.get(
            "ONESTORE_NATIVE_RELOC_EXE",
            str(ROOT / "build" / ("onenb_reloc_file.exe" if os.name == "nt"
                                  else "onenb_reloc_file")),
        )
        relocated = subprocess.run(
            [executable, arch, *(hex(address) for address in addresses), "--all",
             *(["0x40001234"] if imports else [])],
            input=data, capture_output=True, check=False,
        )
        self.assertEqual(relocated.returncode, 0, relocated.stderr.decode(errors="replace"))
        self.assertEqual(relocated.stdout, expected_sections)

    def _reject_invalid_xtensa_relocations(self, compiler: str) -> None:
        cases = (
            ("beq a2, a3, os_target", ".align 256", "conditional branch is out of range"),
            ("call8 os_target", ".byte 0", "call is unaligned or out of range"),
            ("loopnez a2, os_target", ".align 512", "loop is out of range"),
        )
        obj = self.base / "invalid-xtensa.o"
        source = self.base / "invalid-xtensa.S"
        output = self.base / "invalid-xtensa.onenb"
        meta = ROOT / "tests" / "fixtures" / "native_meta.json"
        for instruction, padding, message in cases:
            with self.subTest(instruction=instruction):
                source.write_text(
                    ".section .text.esnb_main,\"ax\",@progbits\n"
                    ".global esnb_main\n"
                    ".type esnb_main,@function\n"
                    "esnb_main:\n"
                    "  entry a1, 32\n"
                    "  .begin no-transform\n"
                    f"  {instruction}\n"
                    "  .end no-transform\n"
                    "  retw.n\n"
                    ".section .text.target,\"ax\",@progbits\n"
                    f"  {padding}\n"
                    "os_target:\n"
                    "  retw.n\n", encoding="ascii",
                )
                compiled = subprocess.run([compiler, "-c", str(source), "-o", str(obj)],
                                          capture_output=True, text=True, check=False)
                self.assertEqual(compiled.returncode, 0, compiled.stderr)
                with self.assertRaisesRegex(FormatError, message):
                    pack_lib(obj, output, "xtensa", meta, [], [], timestamp=0)

        with obj.open("rb") as stream:
            section = ELFFile(stream).get_section_by_name(".text.esnb_main")
            instruction_offset = section["sh_offset"] + 3
        invalid = bytearray(obj.read_bytes())
        invalid[instruction_offset:instruction_offset + 3] = bytes(3)
        obj.write_bytes(invalid)
        with self.assertRaisesRegex(FormatError, "unsupported Xtensa SLOT0_OP instruction"):
            pack_lib(obj, output, "xtensa", meta, [], [], timestamp=0)

    def _test_xtensa_real_relocations(self, compiler: str) -> None:
        kinds = self._compile_and_pack("xtensa", compiler)
        self.assertIn(4, kinds)
        self.assertIn(255, kinds)
        self.assertIn(1, kinds)
        self._compare_native_relocations("xtensa", compiler, "native_runtime.c",
                                         ["esnb_on_unload"], use_cli=True)
        self._compare_native_relocations("xtensa", compiler, "native_xtensa_branches.S", [],
                                         ["es_gpio_read"], nonzero_plt_word=True)
        self._compare_native_relocations("xtensa", compiler, "native_import.c",
                                         ["esnb_add"], ["es_gpio_read"])
        self._reject_invalid_xtensa_relocations(compiler)

    def test_xtensa_real_relocations(self):
        compiler = shutil.which("xtensa-esp32s3-elf-gcc")
        if compiler is None:
            self.skipTest("ESP32-S3 Xtensa toolchain not on PATH")
        self._test_xtensa_real_relocations(compiler)

    def test_esp32_xtensa_real_relocations(self):
        compiler = shutil.which("xtensa-esp32-elf-gcc")
        if compiler is None:
            self.skipTest("ESP32 Xtensa toolchain not on PATH")
        self._test_xtensa_real_relocations(compiler)

    def test_riscv_real_relocations(self):
        compiler = shutil.which("riscv32-esp-elf-gcc")
        if compiler is None:
            self.skipTest("RISC-V toolchain not on PATH")
        kinds = self._compile_and_pack("riscv32", compiler)
        self.assertIn(5, kinds)
        self.assertIn(6, kinds)
        self.assertIn(255, kinds)
        self._compare_native_relocations("riscv32", compiler, "native_runtime.c",
                                         ["esnb_on_unload"], use_cli=True)
        self._compare_native_relocations("riscv32", compiler, "native_import.c",
                                         ["esnb_add"], ["es_gpio_read"])

    def test_rejects_non_whitelisted_import(self):
        obj = self.base / "missing.o"
        with self.assertRaisesRegex(FormatError, "whitelist"):
            pack_lib(obj, self.base / "bad.onenb", "xtensa",
                     ROOT / "tests" / "fixtures" / "native_meta.json", [], ["system"])

    def test_rejects_old_native_abi(self):
        meta = json.loads((ROOT / "tests" / "fixtures" / "native_meta.json").read_text(
            encoding="utf-8"))
        meta["abi"] = 1
        meta_path = self.base / "old-meta.json"
        meta_path.write_text(json.dumps(meta), encoding="utf-8")
        with self.assertRaisesRegex(FormatError, "meta.abi must be 2"):
            pack_lib(self.base / "missing.o", self.base / "bad.onenb", "x86_64",
                     meta_path, [], [])

    def test_rejects_ambiguous_native_heap_quotas(self):
        meta = json.loads((ROOT / "tests" / "fixtures" / "native_meta.json").read_text(
            encoding="utf-8"))
        meta_path = self.base / "bad-quota.json"
        for permissions in (["mem_8k", "mem_16k"], ["mem_0k"], ["mem_8"],
                            ["mem_xk"], ["mem_4194304k"]):
            with self.subTest(permissions=permissions):
                meta["permissions"] = permissions
                meta_path.write_text(json.dumps(meta), encoding="utf-8")
                with self.assertRaisesRegex(FormatError, "native memory quota"):
                    pack_lib(self.base / "missing.o", self.base / "bad.onenb", "x86_64",
                             meta_path, [], [])


if __name__ == "__main__":
    unittest.main()
