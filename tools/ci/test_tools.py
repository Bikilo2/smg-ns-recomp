#!/usr/bin/env python3
"""Tests of the report zip and of the launcher's two languages. Needs no game files.

    python3 -m unittest discover -s tools/ci
"""
import contextlib
import io
import os
import re
import sys
import tempfile
import unittest
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, 'smg', 'tools'))
import report  # noqa: E402


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)


class Report(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.home = os.path.join(self.tmp.name, 'home', 'somebody')
        self.save = os.path.join(self.home, 'save')
        self.old = report.REPO, report.command, sys.argv, os.environ.get('HOME')
        self.addCleanup(self.restore)
        report.REPO = os.path.join(self.home, 'repo')
        report.command = lambda *args: '(nothing)'   # no nvidia-smi, vulkaninfo or journal
        os.environ['HOME'] = self.home
        write(os.path.join(report.REPO, 'smg/build/run/output.txt'), ('somebody ran %s/game' % self.home).encode())

    def restore(self):
        report.REPO, report.command, sys.argv, home = self.old
        if home is None:
            del os.environ['HOME']
        else:
            os.environ['HOME'] = home

    def slot(self, user, data, folder=''):
        write(os.path.join(self.save, 'account', user + folder, 'MarioGalaxy', 'GameData.bin'), data)

    def pack(self):
        sys.argv = ['report.py', '--save', self.save]
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            report.main()
        return zipfile.ZipFile(out.getvalue().strip())

    def saves(self, z):
        return sorted(n for n in z.namelist() if n.startswith('save'))

    def test_without_a_save(self):
        with self.pack() as z:
            self.assertEqual(self.saves(z), [])

    def test_the_save_is_copied_whole_without_the_account_or_the_work_copy(self):
        data = bytes(range(256)) * 200
        self.slot('abc123', data)
        self.slot('abc123', b'half written', '.work.42')
        with self.pack() as z:
            self.assertEqual(self.saves(z), ['save/MarioGalaxy/GameData.bin'])
            self.assertEqual(z.read('save/MarioGalaxy/GameData.bin'), data)

    def test_several_users(self):
        self.slot('a', b'1')
        self.slot('b', b'2')
        with self.pack() as z:
            self.assertEqual(self.saves(z), ['save/1/MarioGalaxy/GameData.bin', 'save/2/MarioGalaxy/GameData.bin'])

    def test_texts_lose_the_home_folder_and_the_user_name(self):
        with self.pack() as z:
            self.assertEqual(z.read('output.txt').decode(), '<user> ran ~/game')


class Languages(unittest.TestCase):
    def test_english_and_german_have_the_same_texts(self):
        def keys(code):
            with open(os.path.join(REPO, 'launcher/src/locales', code + '.js'), encoding='utf-8') as f:
                return set(re.findall(r'^\s*"([\w.]+)":', f.read(), re.M))
        self.assertGreater(len(keys('en')), 100)
        self.assertEqual(keys('en') ^ keys('de'), set())


if __name__ == '__main__':
    unittest.main()
