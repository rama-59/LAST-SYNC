"""開発ロビー用ランチャーの経路とクライアントの分離を実接続なしで確認する。"""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from Tools.Launch import StartTestLobby as launcher


class TestLobbyLauncher(unittest.TestCase):
    def test_ssh_route(self):
        """LAN未登録の端末と、自宅の経路がタイムアウトした端末で公開SSHを使用する。"""
        for known in (False, True):
            results = [subprocess.CompletedProcess([], 0 if known else 1)]
            if known:
                results.append(subprocess.TimeoutExpired("ssh", 20))
            results.append(subprocess.CompletedProcess([], 0, b"hk-server\n"))
            with self.subTest(known=known), patch.dict(os.environ, {}, clear=True), \
                    patch.object(Path, "home", return_value=Path("home")), \
                    patch.object(subprocess, "run", side_effect=results) as run:
                ssh = launcher.resolve_ssh()
                self.assertIn("StrictHostKeyChecking=yes", ssh)
                self.assertTrue(ssh[-1].endswith("@" + launcher.WAN))
                self.assertEqual(run.call_count, len(results))

    def test_local_build_takes_priority(self):
        """このPCで作ったRelease版は、検証済みの配布キャッシュより先に選ぶ。"""
        packaged = b"pinned build"
        with tempfile.TemporaryDirectory() as directory, \
                patch.object(launcher, "ROOT", Path(directory)), \
                patch.object(launcher, "CLIENT_SHA", hashlib.sha256(packaged).hexdigest()), \
                patch.object(subprocess, "run") as run:
            cache = launcher.ROOT / "Artifacts/TestLobby" / f"HKClient-{launcher.CLIENT_SHA[:16]}.exe"
            cache.parent.mkdir(parents=True)
            cache.write_bytes(packaged)
            self.assertEqual(launcher.get_client(["ssh"]), cache)

            release = launcher.ROOT / "x64/Release/HKClient.exe"
            release.parent.mkdir(parents=True)
            release.write_bytes(b"local settings UI")
            stamp = release.with_suffix(".exe.sha256")
            stamp.write_text(hashlib.sha256(release.read_bytes()).hexdigest().upper() + "\n", encoding="utf-8-sig")
            self.assertEqual(launcher.get_client(["ssh"]), release)
            release.write_bytes(b"unexpected replacement")
            with self.assertRaises(RuntimeError):
                launcher.get_client(["ssh"])
            self.assertEqual(cache.read_bytes(), packaged)
            run.assert_not_called()

    def test_download_and_cache(self):
        """不一致の実行ファイルを拒否し、通常ビルドを保ったまま検証済みの版だけを再利用する。"""
        data = b"development build"
        with tempfile.TemporaryDirectory() as directory, \
                patch.object(launcher, "ROOT", Path(directory)), \
                patch.object(launcher, "CLIENT_SHA", hashlib.sha256(data).hexdigest()), \
                patch.object(subprocess, "run") as run:
            release = launcher.ROOT / "x64/Release/HKClient.exe"
            release.parent.mkdir(parents=True)
            release.write_bytes(b"existing build")
            with self.assertRaises(RuntimeError):
                launcher.get_client(["ssh"])
            self.assertFalse(list((launcher.ROOT / "Artifacts/TestLobby").iterdir()))
            run.side_effect = lambda *args, **kwargs: kwargs["stdout"].write(data)
            cached = launcher.get_client(["ssh"])
            self.assertEqual(cached.read_bytes(), data)
            self.assertEqual(launcher.get_client(["ssh"]), cached)
            self.assertEqual(run.call_count, 2)
            self.assertEqual(release.read_bytes(), b"existing build")
