#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Keep the unchanged W8 prefix used by the distilled StopWatch build.

Usage: python3 trim.py work/layout.h work/tts.raw weights.bin
This acts on prepare.py's expanded TTS weights, never on model.bin/model.lzma.
"""
import argparse
import hashlib
from pathlib import Path
import re

ORIGINAL = 4_782_976
WEIGHTS = 1_873_280
DECODER = 375_104


def check_layout(header):
    """Reject a different graph before writing a partial model."""
    def match(pattern):
        m = re.search(pattern, header, re.S)
        if not m:
            raise ValueError('Unrecognised layout.h entry: ' + pattern)
        return m[1]
    full = int(match(r'constexpr int modelBytes\s*=\s*(\d+);'))
    cut = int(match(r'constexpr Pair prosody_stack_norm\s*=\s*\{(\d+),'))
    if (full, cut) != (ORIGINAL, WEIGHTS):
        raise ValueError(f'Expected ailog model {ORIGINAL}, prefix {WEIGHTS}, got {full}, {cut}')
    # Compare every retained field to the pinned graph. This also verifies the
    # final encoder projection's scale ends exactly at the first unused block.
    def numbers(s):
        return tuple(map(int, re.findall(r'\d+', s)))
    offset = 0
    def put(n):
        nonlocal offset
        pos = (offset + 127) & ~127
        offset = pos + n
        return pos
    def pair(n, k=1):
        return (put(n*k*4), put(n*4))
    def dense(k, n):
        return (put(k*n), put(n*4), put(n*4), k, n)
    def check(key, expected, kind='Pair'):
        actual = numbers(match(r'constexpr '+kind+' '+key+r'\s*=\s*([^;]+);'))
        if actual != expected:
            raise ValueError(f'Unexpected {key}: {actual} != {expected}')
    for key, rows in (('tokens',53), ('stress',4), ('voices',2), ('frame_voices',2)):
        check(key, (put(192*4*rows),), 'int')
    for key, k, n in [('conv1',576,128), ('conv2',384,128),
                      ('harmonic',192,98), ('noise',192,36)]:
        check(key, dense(k,n), 'Dense')
    for key, n, k in [('duration_norm1',128,1), ('duration_norm2',128,1),
                      ('duration_out',2,128), ('frame_position',192,3),
                      ('prosody_head',3,192), ('prosody_projection',192,3),
                      ('encoder_norm',192,1)]:
        check(key, pair(n,k))
    encoder = ()
    for _ in range(4):
        encoder += (pair(192) + dense(192,576) + dense(192,192) + pair(192)
                    + pair(192,7) + dense(192,640) + dense(640,192))
    check(r'encoder\[\]', encoder, 'Block')
    if offset != cut:
        raise ValueError('The last retained scale would fall outside the map')
    return cut


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ('layout', 'source', 'out'):
        p.add_argument(name, type=Path)
    a = p.parse_args()
    cut = check_layout(a.layout.read_text(encoding='utf-8'))
    raw = a.source.read_bytes()
    if len(raw) != ORIGINAL:
        raise ValueError('Expected tts.raw, byte length ' + str(ORIGINAL))
    if a.out.resolve() in (a.source.resolve(), a.layout.resolve()):
        raise ValueError('Choose a separate output file')
    data = raw[:cut]
    a.out.write_bytes(data)
    print(a.out.name, len(data), hashlib.sha256(data).hexdigest())


if __name__ == '__main__':
    main()
