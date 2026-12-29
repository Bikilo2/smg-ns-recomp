#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Turns a Riivolution mod for the Wii game, still zipped, into a file mod for this game.

    import_mod.py <mod.zip> --romfs <the dump's romfs> --out <folder> [--name <name>]

Writes <out>/<name>/romfs/ and prints one line of JSON about it. The Switch game stores the Wii data byte-swapped, so
nothing is copied as it is: every file is compared with the game's own, and only what changed and can be converted is
written. Models (J3D), sounds (the wave table and its .aw files) and music (.ast) can; everything else is listed as left
out. Nothing from the zip is unpacked to disk, and every name written is one the game already has."""

import argparse
import collections
import json
import os
import shutil
import struct
import sys
import xml.etree.ElementTree as ET
import zipfile
from concurrent.futures import ProcessPoolExecutor

MAX_ENTRY = 256 * 1024 * 1024      # one file of the mod, packed or not
MAX_FILES = 20000


class Bad(Exception):
    """A file that cannot be converted; the text says why."""


# ----- Yaz0 -----------------------------------------------------------------------------------------------------------------

def yaz0(data):
    if data[:4] != b'Yaz0':
        return data
    size = struct.unpack_from('>I', data, 4)[0]
    if size > MAX_ENTRY:
        raise Bad('too large')
    out, i, code, bits = bytearray(), 16, 0, 0
    try:
        while len(out) < size:
            if not bits:
                code, i, bits = data[i], i + 1, 8
            if code & 0x80:
                out.append(data[i])
                i += 1
            else:
                a, b = data[i], data[i + 1]
                i += 2
                dist, length = ((a & 15) << 8 | b) + 1, a >> 4
                if length:
                    length += 2
                else:
                    length, i = data[i] + 0x12, i + 1
                at = len(out) - dist
                if at < 0:
                    raise Bad('damaged')
                if dist >= length:
                    out += out[at:at + length]
                else:
                    out += (out[at:] * (length // dist + 1))[:length]
            code, bits = code << 1, bits - 1
    except IndexError:
        raise Bad('damaged') from None
    return bytes(out[:size])


def yaz0_pack(data):
    out, i, n, seen = bytearray(b'Yaz0' + struct.pack('>I', len(data)) + bytes(8)), 0, len(data), {}
    while i < n:
        code, chunk = 0, bytearray()
        for bit in range(8):
            if i >= n:
                break
            best = where = 0
            for j in reversed(seen.get(data[i:i + 3], ())[-24:]):
                if i - j > 0x1000:
                    break
                length = 3
                while length < 0x111 and i + length < n and data[j + length] == data[i + length]:
                    length += 1
                if length > best:
                    best, where = length, j
                if length == 0x111:
                    break
            step = best if best >= 3 else 1
            if best >= 3:
                dist = i - where - 1
                if best >= 0x12:
                    chunk += bytes((dist >> 8, dist & 255, best - 0x12))
                else:
                    chunk += bytes(((best - 2) << 4 | dist >> 8, dist & 255))
            else:
                code |= 0x80 >> bit
                chunk.append(data[i])
            for k in range(i, i + step):
                seen.setdefault(data[k:k + 3], []).append(k)
            i += step
        out.append(code)
        out += chunk
    return bytes(out)


# ----- archives (RARC on the Wii, CRAR in this game) ------------------------------------------------------------------------

def arc_files(data):
    """{(folder, name), lower case: (entry offset, name, contents)}"""
    magic = data[:4]
    if magic not in (b'RARC', b'CRAR'):
        raise Bad('not an archive')
    e = '>' if magic == b'RARC' else '<'
    hdr, dataoff = struct.unpack_from(e + '2I', data, 8)
    nodes, node_at, count, file_at, _, str_at = struct.unpack_from(e + '6I', data, hdr)
    base, strings = hdr + dataoff, hdr + str_at

    def text(at):
        return data[strings + at:data.index(b'\0', strings + at)].decode('latin1')

    where = {}
    for k in range(min(nodes, MAX_FILES)):
        node = hdr + node_at + 16 * k
        folder = text(struct.unpack_from(e + 'I', data, node + 4)[0])
        n, first = struct.unpack_from(e + 'H', data, node + 10)[0], struct.unpack_from(e + 'I', data, node + 12)[0]
        for f in range(first, min(first + n, count)):
            where[f] = folder
    files = {}
    for f in range(min(count, MAX_FILES)):
        entry = hdr + file_at + 20 * f
        word = struct.unpack_from(e + 'I', data, entry + 4)[0]
        if not word >> 24 & 1:
            continue
        off, size = struct.unpack_from(e + '2I', data, entry + 8)
        if base + off + size > len(data):
            raise Bad('damaged')
        name = text(word & 0xffffff)
        files[(where.get(f, '').lower(), name.lower())] = (entry, name, data[base + off:base + off + size])
    return files


def name_hash(name):
    h = 0
    for c in name.encode('latin1'):
        h = (h * 3 + c) & 0xffff
    return h


def arc_replace(arc, replace):
    """The game's CRAR with other contents. replace: {key of arc_files: (new extension or None, contents)}"""
    files = arc_files(arc)
    out = bytearray(arc)
    hdr, dataoff = struct.unpack_from('<2I', out, 8)
    str_at = struct.unpack_from('<I', out, hdr + 20)[0]
    old_len, mram = struct.unpack_from('<2I', out, 16)
    if mram != old_len:
        raise Bad('the game keeps parts of this archive outside main memory')
    data = bytearray()
    for key, (entry, name, blob) in sorted(files.items(), key=lambda kv: kv[1][0]):
        if key in replace:
            ext, blob = replace[key]
            if ext:
                new = name[:-3] + (ext if name[-3:].islower() else ext.upper())
                at = hdr + str_at + (struct.unpack_from('<I', out, entry + 4)[0] & 0xffffff)
                out[at:at + len(new)] = new.encode('latin1')
                struct.pack_into('<H', out, entry + 2, name_hash(new))
        data += bytes(-len(data) % 32)
        struct.pack_into('<2I', out, entry + 8, len(data), len(blob))
        data += blob
    data += bytes(-len(data) % 32)
    out = out[:hdr + dataoff] + data
    struct.pack_into('<I', out, 4, len(out))
    struct.pack_into('<2I', out, 16, len(data), len(data))
    return bytes(out)


# ----- J3D models -----------------------------------------------------------------------------------------------------------
# A Wii model (J3D2 bdl4/bmd3, big-endian) in the Switch's little-endian form. All sizes stay.

PAD = b'This is padding'
WIDTH = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4}


class Swap:
    def __init__(self, data):
        self.a = bytes(data)
        self.o = bytearray(data)

    def u16(self, p): return struct.unpack_from('>H', self.a, p)[0]
    def u32(self, p): return struct.unpack_from('>I', self.a, p)[0]

    def s2(self, p, n=1):
        self._swap(p, n, 2)

    def s4(self, p, n=1):
        self._swap(p, n, 4)

    def _swap(self, p, n, w):
        if n <= 0:
            return
        if p < 0 or p + n * w > len(self.a):
            raise Bad('damaged model')
        for q in range(p, p + n * w, w):
            self.o[q:q + w] = self.a[q:q + w][::-1]

    def unpadded(self, start, end):
        """where the data of start..end stops and the alignment text begins"""
        i = self.a.find(b'This ', start, end)
        if i >= 0:
            return i
        for n in range(4, 0, -1):     # a short tail of the text, cut off before the next table
            if end - n >= start and self.a[end - n:end] == b'This '[:n]:
                return end - n
        return end

    def names(self, p):
        n = self.u16(p)
        self.s2(p, 2)
        self.s2(p + 4, 2 * n)


def _inf1(s, b, size):
    s.s2(b + 8, 2)
    s.s4(b + 12, 3)
    p = b + s.u32(b + 20)
    while p + 4 <= b + size:
        kind = s.u16(p)
        s.s2(p, 2)
        p += 4
        if kind == 0:
            break


def _vtx1(s, b, size):
    s.s4(b + 8, 14)
    kinds = {}
    p = b + s.u32(b + 8)
    while True:
        attr, typ = s.u32(p), s.u32(p + 8)
        s.s4(p, 3)
        p += 16
        if attr == 0xff:
            break
        kinds[attr] = typ
    offsets = [s.u32(b + 12 + 4 * i) for i in range(13)]
    ends = sorted([o for o in offsets if o] + [size])
    # position, normal, NBT, colour 0 and 1, texture coordinates 0..7
    attrs = [9, 10, 25, 11, 12] + list(range(13, 21))
    for i, o in enumerate(offsets):
        if not o:
            continue
        attr = attrs[i]
        start = b + o
        end = s.unpadded(start, b + ends[ends.index(o) + 1])
        typ = kinds.get(attr, kinds.get(10 if attr == 25 else attr, 4))
        if attr in (11, 12):
            if typ in (0, 3):      # RGB565, RGBA4; RGBA8 is bytes
                s.s2(start, (end - start) // 2)
        elif WIDTH[typ] == 2:
            s.s2(start, (end - start) // 2)
        elif WIDTH[typ] == 4:
            s.s4(start, (end - start) // 4)


def _evp1(s, b, size):
    n = s.u16(b + 8)
    s.s2(b + 8, 2)
    s.s4(b + 12, 4)
    if not n:
        return
    counts, idx, wgt, mtx = (s.u32(b + 12 + 4 * i) for i in range(4))
    total = sum(s.a[b + counts: b + counts + n])
    top = max(s.u16(b + idx + 2 * k) for k in range(total))
    s.s2(b + idx, total)
    s.s4(b + wgt, total)
    s.s4(b + mtx, 12 * (top + 1))


def _drw1(s, b, size):
    n = s.u16(b + 8)
    s.s2(b + 8, 2)
    s.s4(b + 12, 2)
    s.s2(b + s.u32(b + 16), n)


def _jnt1(s, b, size):
    n = s.u16(b + 8)
    s.s2(b + 8, 2)
    s.s4(b + 12, 3)
    entry, remap, names = (s.u32(b + 12 + 4 * i) for i in range(3))
    top = max((s.u16(b + remap + 2 * k) for k in range(n)), default=0)
    s.s2(b + remap, n)
    for k in range(top + 1):
        e = b + entry + 0x40 * k
        s.s2(e)
        s.s4(e + 4, 3)          # scale
        s.s2(e + 16, 4)         # rotation and padding
        s.s4(e + 24, 10)        # translation, radius, box
    s.names(b + names)


def _shp1(s, b, size):
    n = s.u16(b + 8)
    s.s2(b + 8, 2)
    s.s4(b + 12, 8)
    init, remap, names, desc, mtxtab, dl, mtxinit, drawinit = (s.u32(b + 12 + 4 * i) for i in range(8))
    top = max((s.u16(b + remap + 2 * k) for k in range(n)), default=0)
    s.s2(b + remap, n)
    if names:
        s.names(b + names)
    last_mtx = last_draw = 0
    for k in range(top + 1):
        e = b + init + 0x28 * k
        groups, mtx0, draw0 = s.u16(e + 2), s.u16(e + 6), s.u16(e + 8)
        s.s2(e + 2, 5)
        s.s4(e + 12, 7)
        last_mtx = max(last_mtx, mtx0 + groups)
        last_draw = max(last_draw, draw0 + groups)
    # vertex descriptions: pairs of u32 up to 0xFF, several lists behind each other
    p = b + desc
    end = s.unpadded(p, b + min(o for o in (mtxtab, dl, mtxinit, drawinit, size) if o > desc))
    s.s4(p, (end - p) // 4)
    top_table = 0
    for k in range(last_mtx):
        e = b + mtxinit + 8 * k
        count, first = s.u16(e + 2), s.u32(e + 4)
        s.s2(e, 2)
        s.s4(e + 4)
        top_table = max(top_table, first + count)
    s.s2(b + mtxtab, top_table)
    for k in range(last_draw):
        s.s4(b + drawinit + 8 * k, 2)
    # the display lists are the GPU's own command stream and stay big-endian


def _mat3(s, b, size):
    n = s.u16(b + 8)
    s.s2(b + 8, 2)
    s.s4(b + 12, 30)
    off = [s.u32(b + 12 + 4 * i) for i in range(30)]
    ends = sorted({o for o in off if o} | {size})

    def limit(i):
        return b + ends[ends.index(off[i]) + 1]

    def each(i, width, fn):
        if off[i]:
            for p in range(b + off[i], limit(i) - width + 1, width):
                if PAD[:5] in s.a[p:p + width]:     # alignment text, not another entry
                    break
                fn(p)

    # 0 material entries: bytes, then u16 indices from 8 on
    remap = b + off[1]
    top = max(s.u16(remap + 2 * k) for k in range(n))
    s.s2(remap, n)
    for k in range(top + 1):
        e = b + off[0] + 0x14c * k
        s.s2(e + 8, (0x9c - 8) // 2)      # the konst selectors behind it are bytes
        s.s2(e + 0xbc, (0x14c - 0xbc) // 2)
    if off[2]:
        s.names(b + off[2])
    # 4 cull modes: words, but the console's copy turns only those a material points at
    used = max(s.a[b + off[0] + 0x14c * k + 1] for k in range(top + 1))
    s.s4(b + off[4], used + 1)

    def indirect(e):            # matrices, then the coordinate scales as words
        for m in range(3):
            s.s4(e + 0x14 + 0x1c * m, 6)
        s.s4(e + 0x68, 5)

    each(3, 0x138, indirect)

    def texmtx(p):
        s.s4(p + 4, 5)          # centre, scale
        s.s2(p + 0x18, 2)       # rotation, padding
        s.s4(p + 0x1c, 2)       # translation
        s.s4(p + 0x24, 16)      # effect matrix

    each(13, 0x64, texmtx)
    each(14, 0x64, texmtx)
    if off[15]:                 # texture numbers
        start = b + off[15]
        s.s2(start, (s.unpadded(start, limit(15)) - start) // 2)
    each(17, 8, lambda p: s.s2(p, 4))           # TEV register colours, s16

    def fog(p):
        s.s2(p + 2)
        s.s4(p + 4, 4)
        s.s2(p + 0x18, 10)

    each(23, 0x2c, fog)
    each(29, 0x10, lambda p: s.s4(p + 4, 3))    # NBT scale


def _tex1(s, b, size):
    n = s.u16(b + 8)
    s.s2(b + 8, 2)
    s.s4(b + 12, 2)
    head, names = s.u32(b + 12), s.u32(b + 16)
    for k in range(n):
        e = b + head + 0x20 * k
        s.s2(e + 2, 2)           # width, height
        s.s2(e + 10)             # palette entries
        s.s4(e + 12)             # palette offset
        s.s2(e + 26)             # LOD bias
        s.s4(e + 28)             # data offset
    if names:
        s.names(b + names)


BLOCKS = {b'INF1': _inf1, b'VTX1': _vtx1, b'EVP1': _evp1, b'DRW1': _drw1, b'JNT1': _jnt1, b'SHP1': _shp1,
          b'MAT3': _mat3, b'TEX1': _tex1}


def convert_model(data):
    """The model as the game loads it from a .bmd: without the precompiled material list (MDL3) of a .bdl."""
    if data[:8] not in (b'J3D2bdl4', b'J3D2bmd3', b'J3D2bmd2'):
        raise Bad('not a model this can convert')
    try:
        blocks, at = [], 0x20
        for _ in range(struct.unpack_from('>I', data, 12)[0]):
            tag, size = data[at:at + 4], struct.unpack_from('>I', data, at + 4)[0]
            if size < 8 or at + size > len(data):
                raise Bad('damaged model')
            if tag != b'MDL3':
                if tag not in BLOCKS:
                    raise Bad('model with an unknown part ' + tag.decode('latin1'))
                blocks.append(data[at:at + size])
            at += size
        whole = bytearray(data[:0x20]) + b''.join(blocks)
        if data[4:8] == b'bdl4':
            whole[4:8] = b'bmd3'
        struct.pack_into('>2I', whole, 8, len(whole), len(blocks))
        s = Swap(whole)
        s.s4(0, 4)
        at = 0x20
        for block in blocks:
            s.s4(at, 2)
            BLOCKS[block[:4]](s, at, len(block))
            at += len(block)
        return bytes(s.o)
    except (struct.error, IndexError, ValueError, KeyError):
        raise Bad('damaged model') from None


def model_blocks(data):
    """the blocks of a little-endian model, without MDL3"""
    out, at = [], 0x20
    for _ in range(struct.unpack_from('<I', data, 12)[0]):
        size = struct.unpack_from('<I', data, at + 4)[0]
        if size < 8:
            break
        if data[at:at + 4] != b'3LDM':
            out.append(data[at:at + size])
        at += size
    return out


# ----- an archive of the mod against the game's -----------------------------------------------------------------------------

def same_bytes(a, b):
    """byte order aside: swapping moves bytes around but keeps how often each occurs"""
    return len(a) == len(b) and (a == b or collections.Counter(a) == collections.Counter(b))


def table(data, e, encoding):
    """the contents of a BCSV table (.bcsv, .banmt, ...): names and values, wherever the bytes ended up"""
    rows, fields, start, length = struct.unpack_from(e + '4I', data)
    strings = start + rows * length
    if not 0 < fields <= 256 or start != 16 + 12 * fields or rows > 65536 or strings > len(data):
        raise Bad('not a table')
    columns = [struct.unpack_from(e + 'IIHBB', data, 16 + 12 * i) for i in range(fields)]

    def text(at, end):
        return data[at:end if end >= 0 else len(data)].decode(encoding, 'replace')

    out = []
    for r in range(rows):
        row = []
        for _, mask, offset, shift, kind in columns:
            p = start + r * length + offset
            if kind == 1:
                row.append(text(p, p + 32).split('\0')[0])
            elif kind == 6:
                at = strings + struct.unpack_from(e + 'I', data, p)[0]
                row.append(text(at, data.find(b'\0', at)))
            elif kind in (0, 2, 3):
                row.append((struct.unpack_from(e + 'I', data, p)[0] & mask) >> shift)
            elif kind == 4:
                row.append((struct.unpack_from(e + 'H', data, p)[0] & mask) >> shift)
            else:
                row.append(data[p])
        out.append(row)
    return [c[0] for c in columns], out


def same_contents(mine, theirs):
    """is the mod's file the game's own, only stored the Switch way (byte order, UTF-8 for Shift-JIS)?"""
    if same_bytes(mine, theirs):
        return True
    try:
        return table(mine, '>', 'cp932') == table(theirs, '<', 'utf-8')
    except (Bad, struct.error, IndexError):
        pass
    try:
        return mine.decode('cp932').replace('\r', '').rstrip('\0\n') == theirs.decode('utf-8-sig').replace('\r', '').rstrip('\0\n')
    except UnicodeDecodeError:
        return False


def convert_arc(mine, theirs):
    """mine: the mod's archive, theirs: the game's. Returns (new archive or None, names left out)."""
    mod, game = arc_files(yaz0(mine)), None
    packed = theirs[:4] == b'Yaz0'
    plain = yaz0(theirs)
    game = arc_files(plain)
    replace, left = {}, []
    for key, (_, name, blob) in mod.items():
        stem, ext = key[1].rsplit('.', 1) if '.' in key[1] else (key[1], '')
        target = key if key in game else None
        if target is None and ext in ('bdl', 'bmd'):
            target = next((k for k in ((key[0], stem + '.bdl'), (key[0], stem + '.bmd')) if k in game), None)
        if target is None:
            left.append(name)
            continue
        old = game[target][2]
        if ext in ('bdl', 'bmd'):
            if target == key and len(blob) == len(old):
                # the same model in the other byte order converts to what the game has
                try:
                    if model_blocks(convert_model(blob)) == model_blocks(old):
                        continue
                except (Bad, struct.error):
                    pass
            try:
                new = convert_model(blob)
            except Bad:
                left.append(name)
                continue
            replace[target] = ('bmd' if target[1].endswith('.bdl') else None, new)
        elif not same_contents(blob, old):
            left.append(name)
    if not replace:
        return None, left
    new = arc_replace(plain, replace)
    return (yaz0_pack(new) if packed else new), left


# ----- sounds ---------------------------------------------------------------------------------------------------------------

def wave_banks(table, e):
    """{(number, .aw name): [(record offset, record)]} of every wave system in the sound table"""
    magic = b'WSYS' if e == '>' else b'SYSW'
    out, at, number = {}, -1, 0
    while True:
        at = table.find(magic, at + 1)
        if at < 0:
            return out

        def word(p):
            return struct.unpack_from(e + 'I', table, at + p)[0]

        winf = word(16)
        for g in range(min(word(winf + 4), 4096)):
            group = word(winf + 8 + 4 * g)
            name = table[at + group:at + group + 0x70].split(b'\0')[0].decode('latin1')
            out[(number, name.lower())] = [
                (at + w, table[at + w:at + w + 40])
                for w in (word(group + 0x74 + 4 * k) for k in range(min(word(group + 0x70), 65536)))]
        number += 1


def wave(record, e):
    """(format, key), rate, offset, length, loop, loop start, loop end, samples, history"""
    return (record[1:3],) + struct.unpack_from(e + 'f6I', record, 4) + struct.unpack_from(e + '2h', record, 32)


def convert_waves(mine, theirs, mod_waves, game_waves):
    """mine, theirs: the two sound tables (SMR.szs). mod_waves(name), game_waves(name): an .aw file or None.
    Returns (new table or None, {.aw name: contents}, names left out)."""
    mod, game = wave_banks(yaz0(mine), '>'), bytearray(yaz0(theirs))
    old = wave_banks(bytes(game), '<')
    changed, left = {}, []
    for name in sorted({k[1] for k in mod}):
        new, was = mod_waves(name), game_waves(name)
        if new is None or was is None:
            continue
        keys = [k for k in mod if k[1] == name]
        if any(len(mod[k]) != len(old.get(k, ())) for k in keys):
            left.append(name)
            continue
        for k in keys:
            for (_, a), (_, b) in zip(mod[k], old[k]):
                x, y = wave(a, '>'), wave(b, '<')
                if x[2] + x[3] > len(new):
                    left.append(name)
                    break
                if new[x[2]:x[2] + x[3]] != was[y[2]:y[2] + y[3]]:
                    changed[name] = new
            if name in left:
                changed.pop(name, None)
                break
    for k, records in mod.items():
        if k[1] in changed:
            for (_, a), (at, _) in zip(records, old[k]):
                x = wave(a, '>')
                game[at + 1:at + 3] = x[0]
                struct.pack_into('<f6I2h', game, at + 4, *x[1:])
    return (yaz0_pack(bytes(game)) if changed else None), changed, left


# ----- music ----------------------------------------------------------------------------------------------------------------

def convert_stream(data):
    """.ast: the headers turn, the samples stay big-endian in this game too"""
    if data[:4] != b'STRM' or len(data) < 0x40:
        raise Bad('not a stream this can convert')
    out = bytearray(data)

    def swap(at, width):
        out[at:at + width] = out[at:at + width][::-1]

    for at, width in ((0, 4), (4, 4), (10, 2), (12, 2), (14, 2), (16, 4), (20, 4), (24, 4), (28, 4), (32, 4)):
        swap(at, width)
    channels = struct.unpack_from('>H', data, 12)[0]
    at = 0x40
    while at + 0x20 <= len(data):
        if data[at:at + 4] != b'BLCK':
            raise Bad('damaged stream')
        size = struct.unpack_from('>I', data, at + 4)[0]
        swap(at, 4)
        swap(at + 4, 4)
        at += 0x20 + size * channels
    return bytes(out)


# ----- the zip --------------------------------------------------------------------------------------------------------------

def norm(path):
    """'/a//b/' -> ['a', 'b'], lower case. None for a path that climbs out."""
    parts = [p for p in path.replace('\\', '/').split('/') if p not in ('', '.')]
    return None if '..' in parts else [p.lower() for p in parts]


class Mod:
    def __init__(self, archive):
        self.zip = archive
        self.entries = {}
        for info in archive.infolist():
            parts = norm(info.filename)
            if parts and not info.is_dir():
                self.entries['/'.join(parts)] = info
        if len(self.entries) > MAX_FILES:
            raise Bad('tooManyFiles')

    def read(self, entry):
        info = self.entries[entry]
        if info.file_size > MAX_ENTRY:
            raise Bad('too large')
        try:
            with self.zip.open(info) as f:
                data = f.read(MAX_ENTRY + 1)
        except (OSError, RuntimeError, NotImplementedError, zipfile.BadZipFile, EOFError):
            raise Bad('cannot be read from the zip') from None
        except Exception as e:      # zlib.error and the other decompressors' own
            raise Bad('damaged: ' + type(e).__name__) from None
        if len(data) > MAX_ENTRY:
            raise Bad('too large')
        return data

    def mapping(self):
        """({path on the disc: entry}, title, notes) from the Riivolution XML, or from folders named like the game's"""
        files, title, notes = {}, None, []
        for entry in sorted(self.entries):
            if not entry.endswith('.xml'):
                continue
            try:
                data = self.read(entry)
                if len(data) > 1 << 20 or b'<!DOCTYPE' in data or b'<!ENTITY' in data or b'\0' in data:
                    continue
                root = ET.fromstring(data)
            except (Bad, ET.ParseError):
                continue
            if root.tag != 'wiidisc':
                continue
            # the XML sits in <card>/riivolution/, wherever in the zip the card's root is
            parts = entry.split('/')
            card = parts[:-2] if len(parts) > 1 and parts[-2] == 'riivolution' else parts[:-1]
            chosen = self.patches(root, notes)
            section = root.find('./options/section')
            title = title or (section.get('name') if section is not None else None)
            base = norm(root.get('root', '')) or []
            for patch in root.findall('patch'):
                if patch.get('id') not in chosen:
                    continue
                here = norm(patch.get('root', '')) if patch.get('root') else base
                if patch.find('memory') is not None:
                    notes.append('codePatches')
                for item in patch:
                    if item.tag not in ('folder', 'file'):
                        continue
                    external = item.get('external', '')
                    outer = [] if external.startswith('/') else (here or [])
                    source, target = norm(external), norm(item.get('disc', ''))
                    if source is None or target is None or not source:
                        continue
                    source = '/'.join(card + outer + source)
                    if item.tag == 'file':
                        if source in self.entries and target:
                            files['/'.join(target)] = source
                        continue
                    recursive = item.get('recursive', 'true') != 'false'
                    for name in self.entries:
                        if name.startswith(source + '/'):
                            rest = name[len(source) + 1:]
                            if recursive or '/' not in rest:
                                files['/'.join(target + [rest])] = name
        if not files:
            for name in self.entries:
                parts = name.split('/')
                for k, part in enumerate(parts[:-1]):
                    if part in ('objectdata', 'audiores'):
                        files['/'.join(parts[k:])] = name
                        break
        return files, title, sorted(set(notes))

    def patches(self, root, notes):
        """the ids the mod's menu would switch on: the first choice of every option, or everything without a menu"""
        chosen, options = set(), root.findall('./options/section/option')
        for option in options:
            choices = option.findall('choice')
            if len(choices) > 1:
                notes.append('firstChoice')
            if choices:
                chosen.update(p.get('id') for p in choices[0].findall('patch'))
        return chosen if options else {p.get('id') for p in root.findall('patch')}


def game_files(romfs):
    """{path on the disc, lower case: path below romfs with the game's own capitals}"""
    out = {}
    for folder, _, names in os.walk(romfs):
        for name in names:
            rel = os.path.relpath(os.path.join(folder, name), romfs).replace(os.sep, '/')
            out[rel.lower()] = rel
    return out


def mod_name(wanted):
    name = ''.join(c for c in wanted if c.isalnum() or c in ' -_.()').strip(' .')
    return name[:64].strip(' .') or 'Mod'


# ----- the import -----------------------------------------------------------------------------------------------------------

def _arc_job(job):
    path, mine, game_path = job
    try:
        with open(game_path, 'rb') as f:
            theirs = f.read()
        new, left = convert_arc(mine, theirs)
        return path, new, left, None
    except (Bad, struct.error, IndexError, ValueError, KeyError) as e:
        return path, None, [], str(e) or 'damaged'


def import_mod(zip_path, romfs, out, name=None, workers=None):
    game = game_files(romfs)
    if 'objectdata/mario.arc' not in game:
        raise Bad('noGame')
    try:
        archive = zipfile.ZipFile(zip_path)
    except (OSError, zipfile.BadZipFile):
        raise Bad('notZip') from None
    with archive:
        mod = Mod(archive)
        files, title, notes = mod.mapping()
        if not files:
            raise Bad('notRiivolution')
        name = mod_name(name or title or os.path.splitext(os.path.basename(zip_path))[0])
        target = os.path.join(out, name)
        if os.path.lexists(target):
            raise Bad('modExists')
        stage = os.path.join(out, name + '.part')
        shutil.rmtree(stage, ignore_errors=True)
        try:
            written, left, extra = _convert(mod, files, game, romfs, stage, workers)
            if not written:
                raise Bad('nothing')
            os.rename(stage, target)
        finally:
            shutil.rmtree(stage, ignore_errors=True)
    return {'name': name, 'written': len(written), 'files': sorted(written), 'left': sorted(left), 'extra': len(extra), 'notes': notes}


def _convert(mod, files, game, romfs, stage, workers):
    written, left, extra = [], [], []

    def original(path):
        with open(os.path.join(romfs, game[path]), 'rb') as f:
            return f.read()

    def put(path, data):
        dest = os.path.join(stage, 'romfs', game[path])
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, 'wb') as f:
            f.write(data)
        written.append(game[path])

    arcs, waves, table = [], {}, None
    for path, entry in sorted(files.items()):
        ext = path.rsplit('.', 1)[-1]
        if path not in game:
            extra.append(path)
        elif ext == 'arc' and not path.startswith('audiores/'):
            arcs.append((path, entry))
        elif path == 'audiores/smr.szs':
            table = entry
        elif path.startswith('audiores/waves/') and ext == 'aw':
            waves[path.rsplit('/', 1)[-1]] = entry
        else:
            try:
                mine, theirs = mod.read(entry), original(path)
                if ext == 'ast':
                    new = convert_stream(mine)
                    if new != theirs:
                        put(path, new)
                elif not same_contents(yaz0(mine), yaz0(theirs)):
                    left.append(path)
            except (Bad, struct.error) as e:
                left.append(f'{path} ({e})')

    if waves and not table:
        # no table of its own: the game's still fits if every sound stays where it was
        try:
            own = wave_banks(yaz0(original('audiores/smr.szs')), '<')
            for n, entry in sorted(waves.items()):
                path = 'audiores/waves/' + n
                new, was = mod.read(entry), original(path)
                spots = [wave(r, '<') for k in own if k[1] == n for _, r in own[k]]
                if new == was:
                    continue
                if spots and len(new) == len(was):
                    put(path, new)
                else:
                    left.append(path)
        except (Bad, struct.error, IndexError, ValueError) as e:
            left.append(f'audiores/waves ({e})')

    if table:
        try:
            def mine(name):
                return mod.read(waves[name]) if name in waves else None

            def theirs(name):
                path = 'audiores/waves/' + name
                return original(path) if path in game else None

            new, changed, skipped = convert_waves(mod.read(table), original('audiores/smr.szs'), mine, theirs)
            left += ['audiores/waves/' + n for n in skipped]
            if new:
                put('audiores/smr.szs', new)
                for n, data in changed.items():
                    put('audiores/waves/' + n, data)
        except (Bad, struct.error, IndexError, ValueError) as e:
            left.append(f'audiores/smr.szs ({e})')

    def jobs():
        for path, entry in arcs:
            try:
                yield path, mod.read(entry), os.path.join(romfs, game[path])
            except Bad as e:
                left.append(f'{path} ({e})')

    def done(result):
        path, new, inner, error = result
        left.extend(f'{path}: {n}' for n in inner)
        if error:
            left.append(f'{path} ({error})')
        if new:
            put(path, new)

    workers = workers or min(os.cpu_count() or 1, 8)
    if workers > 1 and len(arcs) > 8:
        with ProcessPoolExecutor(workers) as pool:
            batch = []
            for job in jobs():          # in batches, so the whole mod is never in memory at once
                batch.append(job)
                if len(batch) == 64:
                    for result in pool.map(_arc_job, batch):
                        done(result)
                    batch = []
            for result in pool.map(_arc_job, batch):
                done(result)
    else:
        for job in jobs():
            done(_arc_job(job))
    return written, left, extra


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('zip')
    parser.add_argument('--romfs', required=True)
    parser.add_argument('--out', required=True)
    parser.add_argument('--name')
    args = parser.parse_args()
    try:
        print(json.dumps(import_mod(args.zip, args.romfs, args.out, args.name)))
    except Bad as e:
        print(json.dumps({'error': str(e)}))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
