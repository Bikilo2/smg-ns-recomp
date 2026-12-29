#!/usr/bin/env python3
"""Tests of the report zip, of the mod import and of the launcher's two languages. Needs no game files.

    python3 -m unittest discover -s tools/ci
"""
import contextlib
import io
import os
import re
import struct
import sys
import tempfile
import unittest
import zipfile

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(REPO, 'smg', 'tools'))
import import_mod  # noqa: E402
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


def stream(e, samples):
    """a minimal .ast: one block of two channels, in the Wii ('>') or this game's ('<') byte order"""
    magic, block = (b'STRM', b'BLCK') if e == '>' else (b'MRTS', b'KCLB')
    size = len(samples) // 2
    head = magic + struct.pack(e + 'I', 0x20 + len(samples)) + struct.pack('>H', 1) + struct.pack(e + '3H5I', 16, 2, 0xffff, 32000, 4, 0, 4, size)
    return head.ljust(0x40, b'\0') + block + struct.pack(e + 'I', size) + bytes(24) + samples


XML = """<wiidisc version="1">
 <options><section name="Test: Mod/.."><option name="o"><choice name="on"><patch id="p"/></choice></option></section></options>
 <patch id="p"><folder external="/mod/Audio" disc="/AudioRes" recursive="true"/>
  <file external="/mod/evil" disc="/ObjectData/../../escaped"/></patch>
</wiidisc>"""


class ImportMod(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.romfs = os.path.join(self.tmp.name, 'romfs')
        self.out = os.path.join(self.tmp.name, 'out')
        os.makedirs(self.out)
        write(os.path.join(self.romfs, 'ObjectData/Mario.arc'), b'game')
        write(os.path.join(self.romfs, 'AudioRes/Stream/Song.ast'), stream('<', b'abcdefgh'))

    def pack(self, files):
        path = os.path.join(self.tmp.name, 'mod.zip')
        with zipfile.ZipFile(path, 'w') as z:
            for name, data in files.items():
                z.writestr(name, data)
        return path

    def test_riivolution_zip_in_a_wrapper_folder(self):
        path = self.pack({'wrap/riivolution/m.xml': XML, 'wrap/mod/evil': b'x', 'wrap/mod/Audio/stream/SONG.ast': stream('>', b'ABCDEFGH'),
                          'wrap/mod/Audio/new.bin': b'1'})
        done = import_mod.import_mod(path, self.romfs, self.out)
        self.assertEqual(done['name'], 'Test Mod')
        self.assertEqual(done['files'], ['AudioRes/Stream/Song.ast'])   # the game's capitals, not the mod's
        self.assertEqual(done['extra'], 1)
        with open(os.path.join(self.out, 'Test Mod/romfs/AudioRes/Stream/Song.ast'), 'rb') as f:
            self.assertEqual(f.read(), stream('<', b'ABCDEFGH'))
        self.assertEqual(sorted(os.listdir(self.tmp.name)), ['mod.zip', 'out', 'romfs'])   # nothing escaped
        with self.assertRaisesRegex(import_mod.Bad, 'modExists'):
            import_mod.import_mod(path, self.romfs, self.out)

    def test_an_unchanged_file_is_not_a_mod(self):
        path = self.pack({'AudioRes/Stream/Song.ast': stream('>', b'abcdefgh')})
        with self.assertRaisesRegex(import_mod.Bad, 'nothing'):
            import_mod.import_mod(path, self.romfs, self.out)
        self.assertEqual(os.listdir(self.out), [])

    def test_damaged_and_foreign_files_are_left_out(self):
        path = self.pack({'AudioRes/Stream/Song.ast': b'junk', 'ObjectData/Mario.arc': b'Yaz0\0\0\1\0' + bytes(8)})
        with self.assertRaisesRegex(import_mod.Bad, 'nothing'):
            import_mod.import_mod(path, self.romfs, self.out)
        for bad, why in ((self.pack({'readme.txt': b'x'}), 'notRiivolution'), (__file__, 'notZip')):
            with self.assertRaisesRegex(import_mod.Bad, why):
                import_mod.import_mod(bad, self.romfs, self.out)

    def test_sounds_without_a_table_keep_the_games(self):
        record = bytearray(40)
        struct.pack_into('<f6I', record, 4, 32000.0, 0, 4, 0, 0, 0, 4)
        head = bytearray(24)
        struct.pack_into('<I', head, 16, 24)
        table = b'SYSW' + head[4:] + struct.pack('<3I', 0, 1, 36)      # system, then its one group at 36
        table += b'a.aw'.ljust(0x70, b'\0') + struct.pack('<2I', 1, 36 + 0x78) + record
        write(os.path.join(self.romfs, 'AudioRes/SMR.szs'), bytes(table))
        write(os.path.join(self.romfs, 'AudioRes/Waves/A.aw'), b'abcd')
        done = import_mod.import_mod(self.pack({'AudioRes/Waves/a.aw': b'WXYZ'}), self.romfs, self.out, 'one')
        self.assertEqual(done['files'], ['AudioRes/Waves/A.aw'])
        with self.assertRaisesRegex(import_mod.Bad, 'nothing'):        # another size: its own table would be needed
            import_mod.import_mod(self.pack({'AudioRes/Waves/a.aw': b'longer'}), self.romfs, self.out, 'two')

    def test_yaz0_round_trip(self):
        data = b'abcabcabcabc' * 50 + bytes(range(256))
        self.assertEqual(import_mod.yaz0(import_mod.yaz0_pack(data)), data)


class Languages(unittest.TestCase):
    def test_english_and_german_have_the_same_texts(self):
        def keys(code):
            with open(os.path.join(REPO, 'launcher/src/locales', code + '.js'), encoding='utf-8') as f:
                return set(re.findall(r'^\s*"([\w.]+)":', f.read(), re.M))
        self.assertGreater(len(keys('en')), 100)
        self.assertEqual(keys('en') ^ keys('de'), set())


if __name__ == '__main__':
    unittest.main()
