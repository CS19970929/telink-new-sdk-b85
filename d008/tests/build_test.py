"""用临时 Git 工作树和模拟工具链验证开发 BIN/OTA 的构建策略，不生成真实固件。"""
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import build


class BuildTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="d008-build-test-")
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.root = self.work / "repo"
        self.root.mkdir()
        self.app = self.root / "d008"
        self.sdk = self.root / "sdk"
        self.patch_dir = self.root / "patch"
        for directory in (self.app, self.sdk, self.patch_dir):
            directory.mkdir()
        self.source = self.app / "product.c"
        self.source.write_bytes(b"original")
        self.config = self.app / "build_config.json"
        self.config.write_text(json.dumps(dict(cells=16, chemistry="lfp", capacity_dah=200,
                                               sif="lishen", refresh_defaults=True)), encoding="utf-8")
        (self.sdk / "sdk.h").write_bytes(b"sdk")
        (self.patch_dir / "boot.link").write_bytes(b"link")
        self.git("init", "-q")
        self.git("config", "user.name", "D008 test")
        self.git("config", "user.email", "d008-test@example.invalid")
        self.git("config", "commit.gpgsign", "false")
        self.git("add", ".")
        self.git("commit", "-qm", "base")
        self.head = self.git("rev-parse", "HEAD").stdout.strip()
        self.dest = self.root / "bin"
        self.sender = self.work / "sender"
        self.sender.touch()
        self.commands = []
        self.mutate = False
        self.real_run = subprocess.run
        self.addCleanup(patch.stopall)
        patch.multiple(build, ROOT=self.root, APP=self.app, SDK=self.sdk,
                       PATCH=self.patch_dir, CONFIG_FILE=self.config).start()
        patch.object(tempfile, "tempdir", str(self.work)).start()

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.root, check=True,
                              capture_output=True, text=True)

    def fake_run(self, command, **kwargs):
        if command[0] == "git":
            return self.real_run(command, **kwargs)
        self.commands.append(command)
        name = Path(command[0]).stem
        if name == "tc32-elf-objcopy":
            # 仅用于模拟校验流程的 32 字节测试数据，非可运行固件。
            data = bytearray(32)
            data[8:12] = b"KNLT"
            data[24:28] = len(data).to_bytes(4, "little")
            Path(command[-1]).write_bytes(data)
            if self.mutate:
                self.source.write_bytes(b"changed during compilation")
        return subprocess.CompletedProcess(command, 0, stdout=b"done")

    def invoke(self, *args):
        stdout = io.StringIO()
        with patch.object(sys, "argv", ["build.py", *args]), \
             patch.object(build.shutil, "which", return_value=str(self.work / "tc32-elf-gcc")), \
             patch.object(subprocess, "run", side_effect=self.fake_run), \
             patch.object(subprocess, "check_output", return_value=(
                 "00848000 A __SRAM_SIZE\n00847000 A _ram_use_end_\n00010000 A _sstored_\n")), \
             patch("zlib.crc32", return_value=0xffffffff), \
             patch.object(build, "resolve_android_sender", return_value=self.sender), \
             contextlib.redirect_stdout(stdout):
            build.main()
        return stdout.getvalue()

    def test_clean_build(self):
        self.invoke("--image-dir", str(self.dest))
        image, = self.dest.glob("*.bin")
        self.assertIn(self.head[:8] + "-refresh-defaults", image.name)
        self.assertTrue(any("-DD008_BUILD_DIRTY=0" in cmd for cmd in self.commands))

    def test_dirty_bin_and_ota(self):
        self.source.write_bytes(b"edited")
        output = self.invoke("--image-dir", str(self.dest), "--android-ota")
        image, = self.dest.glob("*.bin")
        self.assertIn(self.head[:8] + "-dev", image.name)
        self.assertNotIn("refresh-defaults", image.name)
        self.assertIn("不执行 OTA 默认参数一次性刷新", output)
        self.assertTrue(any("-DD008_BUILD_DIRTY=1" in cmd and
                            f"-DD008_BUILD_ID=0x{self.head[:8]}u" in cmd
                            for cmd in self.commands))
        sender, = [cmd for cmd in self.commands if cmd[0] == str(self.sender)]
        self.assertEqual(sender[-1], "--auto-ota")
        self.assertEqual(Path(sender[2]).read_bytes(), image.read_bytes())
        self.assertNotEqual(Path(sender[2]), image)

    def test_dirty_to_dirty_change_blocks_export(self):
        self.source.write_bytes(b"edited")
        self.mutate = True
        with self.assertRaisesRegex(SystemExit, "构建期间"):
            self.invoke("--image-dir", str(self.dest), "--android-ota")
        self.assertFalse(self.dest.exists())
        self.assertFalse(any(cmd[0] == str(self.sender) for cmd in self.commands))

    def test_snapshot_tracks_content_and_paths(self):
        base = build.source_snapshot()
        self.source.write_bytes(b"edit")
        dirty = build.source_snapshot()
        self.assertNotEqual(base, dirty)
        self.source.write_bytes(b"another edit")
        self.assertNotEqual(dirty, build.source_snapshot())
        self.source.write_bytes(b"original")
        self.assertEqual(base, build.source_snapshot())
        extra = self.app / "extra.h"
        extra.write_bytes(b"new")
        self.assertNotEqual(base, build.source_snapshot())
        extra.unlink()
        self.source.unlink()
        self.assertNotEqual(base, build.source_snapshot())

    def test_commit_change_blocks_export(self):
        snapshot = build.source_snapshot()
        self.git("commit", "--allow-empty", "-qm", "next")
        with self.assertRaisesRegex(SystemExit, "构建期间"):
            build.verify_source(self.head, False, snapshot, build.load_config())

    def test_saved_config_still_required(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as err:
            self.invoke("--profile", "23s-lfp", "--image-dir", str(self.dest))
        self.assertEqual(err.exception.code, 2)
        self.assertFalse(self.dest.exists())

    def test_missing_git_identity_blocks_export(self):
        with patch.object(build, "source_revision", return_value=("", True)), \
             contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as err:
            self.invoke("--image-dir", str(self.dest))
        self.assertEqual(err.exception.code, 2)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
