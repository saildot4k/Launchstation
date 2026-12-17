"""Check the PSX flash driver and service in each linked ELF."""
import argparse
import hashlib
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]

# PS2SDK XFROMMAN v2.3 from wLaunchELF_R3Z's built UNC-BOOT.ELF.
# Its source tree's older fallback IRX also satisfies all imports, but
# mcman_eraseblock returns -2 even when flash_page_erase succeeds.
XFROMMAN_SHA256 = '500c5d4cde5587f5fe743c434fe2e43112b76837e8e3db6e9a9f410e5ae2c46b'


def table(data, magic):
    header = struct.pack('<III8s', magic, 0, 0x203, b'xfromman')
    if data.count(header) != 1:
        raise ValueError('Expected one XFROMMAN v2.3 table of each kind')
    return data.index(header) + len(header)


def verify(path):
    data = path.read_bytes()
    pos = table(data, 0x41E00000)
    imports = set()
    while struct.unpack_from('<I', data, pos)[0] == 0x03E00008:  # jr ra
        imports.add(struct.unpack_from('<H', data, pos + 4)[0])
        pos += 8
    if 42 not in imports:
        raise ValueError('Expected XFROMSERV to import McGetModuleInfo (42)')

    pos = table(data, 0x41C00000)
    exports = []
    for address, in struct.iter_unpack('<I', data[pos:pos + 4 * (max(imports) + 1)]):
        if not address:
            break
        exports.append(address)
    # Reserved export 1 is _dummy. The SDK can publish a v2.3 table with
    # the same no-op function in place of six extended memory-card calls.
    missing = sorted(i for i in imports if i >= len(exports) or exports[i] == exports[1])
    if missing:
        raise ValueError(f'{path}: absent or stubbed XFROMMAN exports {missing}')
    driver = (ROOT / 'iop/__precompiled/xfromman.irx').read_bytes()
    if hashlib.sha256(driver).hexdigest() != XFROMMAN_SHA256:
        raise ValueError('Unexpected XFROMMAN build. Verify block erase returns 0 on success.')
    if driver not in data:
        raise ValueError(f'{path}: missing bundled XFROMMAN')
    print(f'PASS {path}: R3Z XFROMMAN build and all {len(imports)} XFROMSERV imports verified')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('elf', nargs='+', type=Path)
    for elf in parser.parse_args().elf:
        verify(elf)
