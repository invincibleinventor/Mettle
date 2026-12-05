#!/usr/bin/env python3
# Copyright © 2026 invincibleinventor
# SPDX-License-Identifier: MIT

import argparse
import struct
import sys

HEADER_SIZE = 0x58
KERNEL = 2


def wrap(bitcode):
    if bitcode[:4] == b'\xde\xc0\x17\x0b':
        return bitcode
    return struct.pack('<5I', 0x0B17C0DE, 0, 20, len(bitcode), 0) + bitcode


def tag(name, value):
    return name + struct.pack('<H', len(value)) + value


def entry(name, offset, size):
    body = b''.join([
        tag(b'NAME', name.encode() + b'\0'),
        tag(b'TYPE', bytes([KERNEL])),
        tag(b'OFFT', struct.pack('<3Q', 0, 0, offset)),
        tag(b'MDSZ', struct.pack('<Q', size)),
        b'ENDT',
    ])
    return struct.pack('<I', len(body) + 4) + body


def pack(functions):
    modules, entries, offset = [], [], 0
    for name, bitcode in functions:
        module = wrap(bitcode)
        entries.append(entry(name, offset, len(module)))
        modules.append(module)
        offset += len(module)

    table = struct.pack('<I', len(entries)) + b''.join(entries)
    code = b''.join(modules)
    table_offset = HEADER_SIZE
    code_offset = table_offset + len(table)
    total = code_offset + len(code)

    header = b'MTLB' + struct.pack('<HH', 1, 2) + bytes(8)
    header += struct.pack('<Q', total)
    header += struct.pack('<2Q', table_offset, len(table))
    header += struct.pack('<4Q', 0, 0, 0, 0)
    header += struct.pack('<2Q', code_offset, len(code))
    return header + table + code


def main():
    parser = argparse.ArgumentParser(description='Pack AIR bitcode into a metallib.')
    parser.add_argument('-o', '--output', required=True)
    parser.add_argument('functions', nargs='+', metavar='NAME=BITCODE')
    args = parser.parse_args()

    functions = []
    for spec in args.functions:
        name, sep, path = spec.partition('=')
        if not sep or not name or not path:
            parser.error(f'expected NAME=BITCODE, got {spec}')
        with open(path, 'rb') as f:
            functions.append((name, f.read()))

    with open(args.output, 'wb') as f:
        f.write(pack(functions))
    return 0


if __name__ == '__main__':
    sys.exit(main())
