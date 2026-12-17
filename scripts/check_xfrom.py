"""Check the PSX flash service's imports against the driver in each linked ELF."""
import argparse
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parents[1]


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
    if (ROOT / 'iop/__precompiled/xfromman.irx').read_bytes() not in data:
        raise ValueError(f'{path}: missing bundled XFROMMAN')
    print(f'PASS {path}: all {len(imports)} XFROMSERV imports have XFROMMAN implementations')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('elf', nargs='+', type=Path)
    for elf in parser.parse_args().elf:
        verify(elf)
