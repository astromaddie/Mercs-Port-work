"""Run with python3 installer/test_install.py on Linux. No headset or disc needed."""
import hashlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from disc import image_name, safe_name
import receive


class Installation(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.stage = self.base / 'stage'
        self.stage.mkdir()
        self.files = [('app/launch_frame_vr.sh', 3, hashlib.sha256(b'new').hexdigest()),
                      ('game/install/save.dat', 4, hashlib.sha256(b'data').hexdigest())]

    def test_interrupted_or_corrupt(self):
        for payload in (b'new', b'newFAIL'):
            with tempfile.TemporaryDirectory(dir=self.base) as tmp:
                with self.assertRaises(ValueError):
                    receive.receive(io.BytesIO(payload), self.base, Path(tmp), self.files)
                self.assertFalse((self.base / 'app').exists())

    def test_updates_keep_saves(self):
        save = self.base / self.files[1][0]
        save.parent.mkdir(parents=True)
        save.write_bytes(b'my save')
        receive.receive(io.BytesIO(b'newdata'), self.base, self.stage, self.files)
        receive.activate(self.base, self.stage, self.files, {})
        self.assertEqual(save.read_bytes(), b'my save')
        self.assertEqual((self.base / self.files[0][0]).read_bytes(), b'new')

    def test_rollback(self):
        app = self.base / self.files[0][0]
        app.parent.mkdir()
        app.write_bytes(b'old')
        receive.receive(io.BytesIO(b'newdata'), self.base, self.stage, self.files)
        (self.stage / self.files[1][0]).unlink()
        with self.assertRaises(FileNotFoundError):
            receive.activate(self.base, self.stage, self.files, {})
        self.assertEqual(app.read_bytes(), b'old')

    def test_shortcuts(self):
        cfg = self.base / 'config/config.vdf'
        cfg.parent.mkdir()
        cfg.write_bytes(b'"Steam"\n{\n}\n')
        path = self.base / 'userdata/42/config/shortcuts.vdf'
        path.parent.mkdir(parents=True)
        other = receive.field('0', receive.field('appname', 'Existing'))
        path.write_bytes(receive.field('shortcuts', other) + b'\x08')
        changes = receive.shortcut(self.base, self.base, 'Test VR')
        self.assertIn(other, changes[path])
        self.assertIn(b'SteamLinuxRuntime_4-arm64', changes[cfg])
        self.assertEqual(receive.parse(changes[path])[0]['shortcuts']['1']['openvr'], 1)
        for p, data in changes.items():
            p.write_bytes(data)
        with patch('receive.subprocess.run', side_effect=AssertionError):
            with receive.registration(self.base, self.base, dict(register=True, title='Test VR')) as edits:
                self.assertFalse(edits)

    def test_external_paths(self):
        for name in ('..', '../app', r'C:\test', 'A/B', ''):
            with self.assertRaises(ValueError):
                safe_name(name)
        with self.assertRaises(ValueError):
            image_name(b'FILE "../external.bin" BINARY\n')
        (self.base / 'game').symlink_to(self.stage)
        with self.assertRaises(ValueError):
            receive.receive(io.BytesIO(b'newdata'), self.base, self.stage, self.files)


if __name__ == '__main__':
    unittest.main()
