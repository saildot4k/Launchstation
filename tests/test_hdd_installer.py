"""Installer parser/filesystem regression tests on sparse host images only.

No network or bundled payloads needed. e2fsck/debugfs/fsck.fat independently
check generated metadata when installed (CI installs these tools).
"""
from pathlib import Path
import ctypes as c
import errno
import gzip
import io
import json
import os
import re
import shutil
import subprocess
import tarfile
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]

class Extent(c.Structure):
    _fields_ = [('start', c.c_uint32), ('sectors', c.c_uint32)]
class Install(c.Structure):
    _fields_ = [('flags', c.c_uint), ('jail', c.c_int), ('commit', c.c_char * 41),
                ('stage', c.c_char * 1024), ('ca_path', c.c_char * 1024), ('error', c.c_char * 256),
                ('sizes', c.c_uint32 * 15), ('hashes', (c.c_char * 41) * 15),
                ('archives', (c.c_char * 128) * 2), ('linux', Extent * 10), ('owner', c.c_ubyte * 20), ('owned', c.c_uint), ('ready', c.c_uint), ('ca_data', c.c_void_p), ('ca_size', c.c_uint), ('music_mb', c.c_uint), ('contents_mb', c.c_uint), ('linux_home_mb', c.c_uint), ('reserved_mb', c.c_uint), ('game_launcher', c.c_uint), ('launcher_files', c.c_void_p), ('launcher_count', c.c_uint), ('language', c.c_char * 52), ('archive_item', c.c_char * 96), ('channels', c.c_char * 128)] + [(name, c.c_uint) for name in ('recovery_attempts','stage_ready','manifest_ready','downloaded_assets','downloaded_launchers','applied','populated','committed','apa_sectors','resumed')]
class Entry(c.Structure):
    _fields_ = [('name', c.c_char * 1024), ('link', c.c_char * 1024)] + [
        (n, c.c_uint32) for n in ('size', 'mode', 'uid', 'gid', 'mtime', 'major', 'minor')] + [('type', c.c_char)]
READ = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_uint, c.c_void_p)
ZERO = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_uint32)
FLUSH = c.CFUNCTYPE(c.c_int, c.c_void_p)
class DiskIo(c.Structure):
    _fields_ = [('context', c.c_void_p), ('read', READ), ('write', READ), ('zero', ZERO),
                ('flush', FLUSH), ('apa', c.c_void_p), ('progress', c.c_void_p)]
AREAD = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_uint32, c.c_void_p, c.c_uint)
DATA = c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p, c.c_uint)
BEGIN = c.CFUNCTYPE(c.c_int, c.c_void_p, c.POINTER(Entry))
class ArchiveIo(c.Structure):
    _fields_ = [('context', c.c_void_p), ('read', AREAD), ('write', DATA)]
class Sink(c.Structure):
    _fields_ = [('context', c.c_void_p), ('begin', BEGIN), ('data', DATA), ('end', FLUSH)]

class Disk:
    def __init__(self, path, mib):
        self.fd = os.open(path, os.O_CREAT | os.O_TRUNC | os.O_RDWR, 0o600)
        self.size = mib * 1024 * 1024
        os.ftruncate(self.fd, self.size)
        self.fail = False
        self.fail_write = None
        self.reads = 0
        self.writes = None
        def read(_, lba, n, target):
            self.reads += 1
            if self.fail or (lba + n) * 512 > self.size: return -errno.EIO
            data = os.pread(self.fd, n * 512, lba * 512)
            if len(data) != n * 512: return -errno.EIO
            c.memmove(target, data, len(data)); return 0
        def write(_, lba, n, data):
            if self.fail or (lba + n) * 512 > self.size: return -errno.EIO
            if self.fail_write and self.fail_write(lba, n): return -errno.EIO
            payload = c.string_at(data, n * 512)
            if self.writes is not None: self.writes.append((lba, n, payload))
            return 0 if os.pwrite(self.fd, payload, lba * 512) == n * 512 else -errno.EIO
        def zero(_, lba, n):
            if self.fail or (lba + n) * 512 > self.size: return -errno.EIO
            offset = lba * 512
            while n:
                amount = min(n, 128)
                if os.pwrite(self.fd, bytes(amount * 512), offset) != amount * 512: return -errno.EIO
                offset += amount * 512; n -= amount
            return 0
        self.callbacks = READ(read), READ(write), ZERO(zero), FLUSH(lambda _: 0)
        self.io = DiskIo(None, *self.callbacks, None, None)
    def close(self): os.close(self.fd)

def archive_io(data, output):
    def read(_, offset, target, size):
        if offset + size > len(data): return -errno.EIO
        c.memmove(target, data[offset:offset + size], size); return 0
    def write(_, source, size): output.append(c.string_at(source, size)); return 0
    callbacks = AREAD(read), DATA(write)
    return ArchiveIo(None, *callbacks), callbacks

def tar(entries, fmt=tarfile.GNU_FORMAT):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode='w', format=fmt) as t:
        for name, kind, data in entries:
            e = tarfile.TarInfo(name); e.type = kind.encode(); e.uid = 100; e.gid = 200
            e.mode = 0o751; e.mtime = 1700000000
            if kind == '0': e.size = len(data); t.addfile(e, io.BytesIO(data))
            else:
                if kind in ('1', '2'): e.linkname = data
                if kind in ('3', '4'): e.devmajor = 8; e.devminor = 1
                t.addfile(e)
    return gzip.compress(out.getvalue(), mtime=0)

with tempfile.TemporaryDirectory(prefix='hdd-installer-') as directory:
    d = Path(directory)
    libpath = d / 'installer.so'
    subprocess.run(['gcc', '-shared', '-fPIC', '-O1', '-g', '-std=c99', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=undefined', '-I', str(ROOT / 'include'),
                    *[str(ROOT / 'src' / (n + '.c')) for n in
                      ('hdd_install_plan', 'hdd_install_recovery', 'install_archive', 'install_tar', 'install_ext2', 'install_psbbn_media')],
                    '-lz', '-o', str(libpath)], check=True)
    lib = c.CDLL(str(libpath))
    lib.hddInstallCommit.argtypes = [c.c_char_p, c.c_void_p]
    lib.hddInstallAssetMetadata.argtypes = [c.c_char_p, c.c_char_p, c.c_void_p]
    lib.hddInstallArchiveMetadata.argtypes = [c.c_char_p, c.c_char_p, c.c_void_p, c.c_void_p]
    lib.hddInstallConfig.argtypes = [c.POINTER(Install), c.c_int, c.c_void_p, c.c_size_t]
    lib.installZipExtract.argtypes = [c.POINTER(ArchiveIo), c.c_uint32, c.c_char_p, c.c_uint32, c.c_void_p]
    lib.installTarGzip.argtypes = [c.POINTER(ArchiveIo), c.c_uint32, c.POINTER(Sink)]
    lib.installExt2Create.argtypes = [c.c_void_p, c.POINTER(DiskIo), c.c_uint32, c.c_uint32, c.c_uint32]
    lib.installExt2Open.argtypes = lib.installExt2Create.argtypes
    lib.installExt2Begin.argtypes = [c.c_void_p, c.POINTER(Entry)]
    lib.installExt2Data.argtypes = [c.c_void_p, c.c_void_p, c.c_uint]
    for n in ('End', 'Finish', 'Free'): getattr(lib, 'installExt2' + n).argtypes = [c.c_void_p]
    lib.installPsbbnMusic.argtypes = [c.POINTER(DiskIo), c.c_uint32, c.c_uint32, c.c_uint32]
    lib.installPsbbnSwap.argtypes = [c.POINTER(DiskIo), c.c_uint32, c.c_uint32]
    hashbuf, namebuf, size = c.create_string_buffer(41), c.create_string_buffer(128), c.c_uint32()
    sha = 'a' * 40
    assert lib.hddInstallCommit(json.dumps({'object': {'sha': sha, 'type': 'commit'}}).encode(), hashbuf) == 1
    assert hashbuf.value == sha.encode()
    for bad in (b'{}', b'{"object":{"sha":"a","type":"commit"}}', b'{"object":{"sha":"x"},', b'[]', b'"\\'):
        assert lib.hddInstallCommit(bad, hashbuf) == 0
    meta = [{'name': 'target', 'type': 'file', 'size': 200}]
    assert lib.hddInstallAssetMetadata(json.dumps(meta).encode(), b'target', c.byref(size)) == 1
    assert size.value == 200
    assert lib.hddInstallAssetMetadata(json.dumps(meta * 2).encode(), b'target', c.byref(size)) == 0
    assert lib.hddInstallAssetMetadata(json.dumps([{'name':'target','nested':meta[0]}]).encode(), b'target', c.byref(size)) == 0
    files = [{'name': 'pack-v' + v + '.tar.gz', 'size': '140000000'} for v in ('4.9.9', '4.10.1', '4.10.0')]
    assert lib.hddInstallArchiveMetadata(json.dumps({'files': files}).encode(), b'pack-v', namebuf, c.byref(size)) == 1
    assert namebuf.value == b'pack-v4.10.1.tar.gz' and size.value == 140000000
    files[1]['size'] = 'bad'
    assert lib.hddInstallArchiveMetadata(json.dumps({'files': files}).encode(), b'pack-v', namebuf, c.byref(size)) == 0
    for jail, flags in ((0, 1), (0, 3), (1, 7)):
        config = c.create_string_buffer(4096); settings = Install(flags=flags, jail=jail, commit=sha.encode())
        assert lib.hddInstallConfig(c.byref(settings), 1, config, len(config)) > 0
        text = config.value.decode()
        assert ('boot_auto = $PSBBN\n' in text) == bool(jail)
        assert ('-dev9=NICHDD' in text) == bool(jail)
        assert ('ata0:/APPS/' in text) == bool(jail)
        assert ('hdd0:__common:pfs:/APPS/' in text) == bool(flags & 2 and not jail)
        assert lib.hddInstallConfig(c.byref(settings), 0, config, 12) < 0
    print('PASS: commit/asset/version metadata bounds and layout-specific boot settings')

    # Both Launchstation and the upstream PC tool create supported ext2 volumes.
    for upstream in (False, True):
        if upstream and not shutil.which('mke2fs'):
            continue
        path = d / ('upstream.img' if upstream else 'existing.img')
        disk = Disk(path, 508)
        fs = c.c_void_p()
        if upstream:
            subprocess.run(['mke2fs', '-qF', '-t', 'ext2', '-b', '4096', '-I', '128', '-O',
                            '^large_file,^dir_index,^extent,^huge_file,^flex_bg,^has_journal,^ext_attr,^resize_inode',
                            str(path)], capture_output=True, check=True)
            assert lib.installExt2Open(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1) == 0
        else:
            assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1) == 0
        for name, data in ((b'keep', b'data'), (b'update', b'before')):
            entry = Entry(name=name, type=b'0', mode=0o644, size=len(data))
            assert lib.installExt2Begin(fs, c.byref(entry)) == 0
            assert lib.installExt2Data(fs, data, len(data)) == 0 and lib.installExt2End(fs) == 0
        assert lib.installExt2Finish(fs) == 0
        lib.installExt2Free(fs)
        assert lib.installExt2Open(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 2) == 0
        entry = Entry(name=b'update', type=b'0', mode=0o644, size=5)
        assert lib.installExt2Begin(fs, c.byref(entry)) == 0
        assert lib.installExt2Data(fs, b'after', 5) == 0 and lib.installExt2End(fs) == 0
        assert lib.installExt2Finish(fs) == 0
        lib.installExt2Free(fs)
        disk.close()
        if shutil.which('e2fsck'):
            subprocess.run(['e2fsck', '-fn', str(path)], capture_output=True, check=True)
        if shutil.which('debugfs'):
            for name, expected in (('keep', b'data'), ('update', b'after')):
                assert subprocess.check_output(['debugfs', '-R', f'cat /{name}', str(path)], stderr=subprocess.DEVNULL) == expected
        path.unlink()
    print('PASS: existing Launchstation and mke2fs ext2 volumes accept replacements and preserve other files')

    # Public writer API: payload sectors are written once, in existing-RPC-sized
    # batches. A partial final block includes zero padding in that same write.
    disk = Disk(d / 'batches.img', 128); fs = c.c_void_p()
    assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1) == 0
    disk.writes = []
    batch_bytes = 64 * 1024
    direct_bytes = 12 * 4096
    e = Entry(name=b'payload', type=b'0', size=direct_bytes + batch_bytes + 17, mode=0o644)
    assert lib.installExt2Begin(fs, c.byref(e)) == 0
    assert lib.installExt2Data(fs, b'Z' * e.size, e.size) == 0
    assert lib.installExt2Sync(fs) == -errno.EINVAL
    assert lib.installExt2End(fs) == 0
    assert lib.installExt2Sync(fs) == 0
    assert os.pread(disk.fd, 2, 1024 + 58) == b'\x02\x00'
    writes_after_sync = len(disk.writes)
    assert lib.installExt2Sync(fs) == 0 and len(disk.writes) == writes_after_sync
    payload_writes = [w for w in disk.writes if w[2].startswith(b'Z' * 512)]
    # The indirect map splits the first twelve data blocks from the next run.
    assert [(n, len(data)) for _, n, data in payload_writes] == [(96, direct_bytes), (128, batch_bytes)]
    tail = [w for w in disk.writes if w[2].startswith(b'Z' * 17 + b'\0')]
    assert len(tail) == 1 and tail[0][1] == 8 and tail[0][2] == b'Z' * 17 + bytes(4096 - 17)
    for lba, sectors, _ in payload_writes + tail:
        for block in range(lba, lba + sectors, 8):
            assert sum(start <= block < start + n for start, n, _ in disk.writes) == 1
    assert lib.installExt2Finish(fs) == 0
    lib.installExt2Free(fs); disk.close()
    if shutil.which('e2fsck'):
        subprocess.run(['e2fsck', '-fn', str(d / 'batches.img')], check=True, capture_output=True)
    # Cross both indirection boundaries and evict the first doubly indirect
    # leaf. Odd-sized chunks exercise the writer independently of tar batching.
    image = d / 'indirect.img'
    disk = Disk(image, 128); fs = c.c_void_p()
    assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1) == 0
    size = (12 + 2 * 1024) * 4096 + 137
    content = (bytes(range(251)) * ((size + 250) // 251))[:size]
    e = Entry(name=b'large', type=b'0', size=size, mode=0o644)
    assert lib.installExt2Begin(fs, c.byref(e)) == 0
    reads_before = disk.reads
    disk.writes = []
    for offset in range(0, size, 73017):
        chunk = content[offset:offset + 73017]
        assert lib.installExt2Data(fs, chunk, len(chunk)) == 0
    assert lib.installExt2End(fs) == 0
    assert disk.reads - reads_before <= 4
    assert len(disk.writes) <= (size + batch_bytes - 1) // batch_bytes + 12
    assert lib.installExt2Finish(fs) == 0
    lib.installExt2Free(fs); disk.close()
    if shutil.which('e2fsck'):
        subprocess.run(['e2fsck', '-fn', str(image)], check=True, capture_output=True)
    if shutil.which('debugfs'):
        extracted = subprocess.run(['debugfs', '-R', 'cat large', str(image)], check=True, capture_output=True)
        assert extracted.stdout == content

    for fail_map in (False, True):
        image = d / ('indirect-failure.img' if fail_map else 'batch-failure.img')
        disk = Disk(image, 128); fs = c.c_void_p()
        assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1) == 0
        e = Entry(name=b'payload', type=b'0', size=3, mode=0o644)
        assert lib.installExt2Begin(fs, c.byref(e)) == 0
        assert lib.installExt2Data(fs, b'old', e.size) == 0
        assert lib.installExt2End(fs) == 0
        root_inode = os.pread(disk.fd, 128, 4 * 4096 + 128)
        root_dir = int.from_bytes(root_inode[40:44], 'little') * 4096
        original_entries = os.pread(disk.fd, 4096, root_dir)
        assert b'payload' in original_entries
        e.size = 15 * 4096 if fail_map else 32768
        assert lib.installExt2Begin(fs, c.byref(e)) == 0
        assert lib.installExt2Data(fs, b'Z' * e.size, e.size) == 0
        disk.writes = []
        if fail_map:
            # Let the last three payload blocks reach disk before failing
            # the single-block write of the indirect map.
            disk.fail_write = lambda _, n: n == 8
        else:
            disk.fail = True
        assert lib.installExt2End(fs) == -errno.EIO
        assert [n for _, n, _ in disk.writes] == ([24] if fail_map else [])
        disk.fail = False
        disk.fail_write = None
        assert lib.installExt2End(fs) == -errno.EIO and lib.installExt2Finish(fs) < 0
        assert os.pread(disk.fd, 2, 1024 + 58) == b'\x02\x00'  # Never marked clean.
        assert os.pread(disk.fd, 4096, root_dir) == original_entries
        lib.installExt2Free(fs); disk.close()
        if shutil.which('debugfs'):
            original = subprocess.run(['debugfs', '-R', 'cat payload', str(image)], check=True, capture_output=True)
            assert original.stdout == b'old'
    print('PASS: 64 KiB ext2 batches, bounded indirect block I/O, exact file bytes and failed replacements preserve directory entries')

    # Both archive formats: exact payload, CRC failures, traversal and truncated input.
    out = io.BytesIO()
    expected = b'font and OSD resources' * 2000
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z: z.writestr('extras/FNTOSD', expected)
    zipped = out.getvalue(); extracted = []
    zi, keep = archive_io(zipped, extracted)
    assert lib.installZipExtract(c.byref(zi), len(zipped), b'extras/FNTOSD', 100000, None) == 0
    assert b''.join(extracted) == expected
    assert lib.installZipExtract(c.byref(zi), len(zipped), b'extras/FNTOSD', 10, None) < 0
    assert lib.installZipExtract(c.byref(zi), len(zipped), b'extras/missing', 100000, None) < 0
    broken = bytearray(zipped); broken[50] ^= 0x55
    zi, keep = archive_io(bytes(broken), [])
    assert lib.installZipExtract(c.byref(zi), len(broken), b'extras/FNTOSD', 100000, None) < 0

    image = d / 'linux.img'; disk = Disk(image, 128); fs = c.c_void_p()
    assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1700000000) == 0
    entries = [('late/sub/child', '5', ''), ('late', '5', ''), ('late/sub', '5', ''), ('etc', '5', ''), ('usr', '5', ''), ('usr/lib', '5', ''), ('bin', '5', ''),
               ('dev', '5', ''), ('etc/settings', '0', b'a' * 13000), ('bin/tool', '0', b'ELF fixture'),
               ('bin/tool-link', '1', 'bin/tool'), ('bin/tool-peer', '1', 'bin/tool'), ('usr/lib/lib:fixture', '0', b'colon name'),
               ('etc/symbolic', '2', '/usr/lib/libc.so'), ('etc/long-symbolic', '2', '/' + 'target/' * 20),
               ('dev/sda1', '4', ''), ('dev/console', '3', ''), ('dev/pipe', '6', ''),
               ('usr/lib/' + 'long-name' * 20, '0', b'GNU/PAX long paths'),
               ('usr/large', '0', b'0123456789ABCDEF' * (6 * 1024 * 1024 // 16))]
    seen = []
    def begin(_, e):
        seen.append(e.contents.name.decode()); return lib.installExt2Begin(fs, e)
    callbacks = BEGIN(begin), DATA(lambda _, p, n: lib.installExt2Data(fs, p, n)), FLUSH(lambda _: lib.installExt2End(fs))
    sink = Sink(None, *callbacks)
    def extract(payload, dest=sink):
        ti, refs = archive_io(payload, [])
        return lib.installTarGzip(c.byref(ti), len(payload), c.byref(dest))
    assert extract(tar(entries)) == 0
    overlay = [('etc', '5', ''), ('etc/settings', '0', b'new settings'), ('usr/large', '0', b'z' * (2 * 1024 * 1024)),
               ('etc/symbolic', '0', b'replaced symlink'), ('etc/long-symbolic', '2', '/short'),
               ('bin/tool', '0', b'replaced binary'), ('bin/other', '0', b'other binary'), ('bin/tool-link', '1', 'bin/other')]
    assert extract(tar(overlay, tarfile.PAX_FORMAT)) == 0
    # The installer replaces archive-provided Navigator shortcuts with the
    # chosen launcher and the apps that were actually installed.
    assert extract(tar([('bn/sysconf/shortcut_0', '0', b'old launcher')])) == 0
    settings = Install(flags=7, jail=1, game_launcher=1)
    shortcut = c.create_string_buffer(1024)
    length = lib.hddInstallGameShortcut(c.byref(settings), shortcut, len(shortcut))
    assert length > 0 and b'NHDDL file%3A' in shortcut.value and b'PP.LAUNCHER' in shortcut.value
    entry = Entry(name=b'bn/sysconf/shortcut_0', size=length, mode=0o644, type=b'0')
    assert lib.installExt2Begin(fs, c.byref(entry)) == 0
    assert lib.installExt2Data(fs, shortcut, length) == 0 and lib.installExt2End(fs) == 0
    assert lib.installExt2Finish(fs) == 0
    lib.installExt2Free(fs); disk.close()
    if shutil.which('e2fsck'):
        subprocess.run(['e2fsck', '-fn', str(image)], check=True, capture_output=True)
    if shutil.which('debugfs'):
        def debug(command): return subprocess.run(['debugfs', '-R', command, str(image)], check=True, capture_output=True).stdout.decode()
        target = d / 'settings'
        debug('dump etc/settings ' + str(target)); assert target.read_bytes() == b'new settings'
        target.unlink(); debug('dump usr/large ' + str(target)); assert target.read_bytes() == b'z' * (2 * 1024 * 1024)
        target.unlink(); debug('dump bin/tool-peer ' + str(target)); assert target.read_bytes() == b'ELF fixture'
        target.unlink(); debug('dump bin/tool ' + str(target)); assert target.read_bytes() == b'replaced binary'
        target.unlink(); debug('dump bn/sysconf/shortcut_0 ' + str(target)); assert target.read_bytes() == shortcut.value
        assert '0751' in debug('stat late/sub')
        stat = debug('stat bin/tool')
        assert '0751' in stat and 'User:   100' in stat and 'Group:   200' in stat
        other = re.search(r'Inode: (\d+)', debug('stat bin/other')).group(1)
        assert re.search(r'Inode: (\d+)', debug('stat bin/tool-link')).group(1) == other
        assert 'block special' in debug('stat dev/sda1') and '08:01' in debug('stat dev/sda1')
        assert 'character special' in debug('stat dev/console')
    print('PASS: ext2 permissions, links, devices, GNU/PAX names, double indirection and language replacement; independent fsck')

    noop = (BEGIN(lambda _, e: 0), DATA(lambda _, p, n: 0), FLUSH(lambda _: 0))
    discard = Sink(None, *noop)
    probes = []
    bounded = AREAD(lambda _, offset, target, count: probes.append((offset, count)) or -errno.EIO)
    large = ArchiveIo(None, bounded, DATA(lambda *_: 0))
    for compressed in (512 * 1024 * 1024 + 1, 979061613, 1024 * 1024 * 1024):
        probes.clear()
        assert lib.installTarGzip(c.byref(large), compressed, c.byref(discard)) == -errno.EIO and probes
    probes.clear()
    assert lib.installTarGzip(c.byref(large), 1024 * 1024 * 1024 + 1, c.byref(discard)) == -errno.EINVAL and not probes
    valid = tar([('safe', '0', b'payload')])
    damaged = bytearray(valid); damaged[-8] ^= 1
    for payload in (valid[:-8], bytes(damaged), valid + b'junk', tar([('../escape', '0', b'x')]),
                    tar([('/absolute', '0', b'x')]), tar([('escape', '1', '../target')])):
        assert extract(payload, discard) < 0
    raw = gzip.decompress(tar([('multi', '0', bytes(range(256)) * 768)]))
    input_size = 128 * 1024
    for split in (513, input_size - 100, input_size + 513):
        first = gzip.compress(raw[:split], compresslevel=0, mtime=0)
        if split == input_size - 100:
            # End a gzip member exactly where the reader refills.
            comment_size = input_size - len(first)
            assert comment_size > 0
            first = first[:3] + b'\x10' + first[4:10] + b'x' * (comment_size - 1) + b'\0' + first[10:]
            assert len(first) == input_size
        second = gzip.compress(raw[split:], mtime=0)
        assert extract(first + second, discard) == 0
        second_crc = bytearray(second)
        second_crc[-8] ^= 1
        assert extract(first + second_crc, discard) == -errno.EINVAL
    empty = gzip.compress(b'', mtime=0)
    assert extract(empty + valid + empty, discard) == 0
    assert extract(valid + gzip.compress(b'nonzero tar padding', mtime=0), discard) == -errno.EINVAL

    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode='w', format=tarfile.PAX_FORMAT,
                      pax_headers={'mtime': '123.75', 'uid': '400', 'gid': '500'}) as archive:
        for name, overrides in [('global', {}), ('local', {'mtime': '-1.5', 'uid': '600'}), ('next', {})]:
            entry = tarfile.TarInfo(name)
            entry.pax_headers = overrides
            archive.addfile(entry)
    metadata = []
    def remember_metadata(_, e):
        entry = e.contents
        metadata.append((entry.name, entry.uid, entry.gid, entry.mtime))
        return 0
    pax_sink = Sink(None, BEGIN(remember_metadata), noop[1], noop[2])
    assert extract(gzip.compress(out.getvalue(), mtime=0), pax_sink) == 0
    assert metadata == [(b'global', 400, 500, 123), (b'local', 600, 500, 0xFFFFFFFE),
                        (b'next', 400, 500, 123)]
    print('PASS: gzip member boundaries and checksums, global PAX ownership and signed PAX timestamps')
    disk = Disk(d / 'fail.img', 64); disk.fail = True; fs = c.c_void_p()
    assert lib.installExt2Create(c.byref(fs), c.byref(disk.io), 0, disk.size // 512, 1) < 0 and not fs.value
    disk.close()
    print('PASS: truncated/corrupt archives, traversal, output limits and disk I/O errors are rejected')

    music = d / 'music.img'; disk = Disk(music, 1020)
    assert lib.installPsbbnMusic(c.byref(disk.io), 0, disk.size // 512, 123) == 0
    disk.close()
    if shutil.which('fsck.fat'): subprocess.run(['fsck.fat', '-vn', str(music)], check=True, capture_output=True)
    swap = d / 'swap.img'; disk = Disk(swap, 124)
    assert lib.installPsbbnSwap(c.byref(disk.io), 0, disk.size // 512) == 0
    assert os.pread(disk.fd, 10, 4086) == b'SWAPSPACE2'; disk.close()
    print('PASS: PSBBN music FAT32 and swap volumes')
