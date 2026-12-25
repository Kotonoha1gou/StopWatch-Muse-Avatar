#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the sizes and SHA-256 digests of the three StopWatch model files."""
import argparse
import hashlib
from pathlib import Path
import stat
import sys

MODELS = {
    "weights.bin": (1_873_280, "564e1c9a25bc15e3a53ea82417d7cb577fa8643dc13c01c49be409c8060aa17d"),
    "decoder.bin": (375_104, "6a225ebebeb0f08469e3270707eacfb6dd2747bcd2cca22ee402d01f579fd20b"),
    "yomi.bin": (6_822_264, "4a59dfa926d68f93e37e16774fcfe73ba6d28f86ff7af3b426eaf2d0c39645ed"),
}


def check(path, size, expected):
    try:
        info = path.stat()
        if not stat.S_ISREG(info.st_mode):
            return "expected a regular file"
        if info.st_size != size:
            return f"expected {size} bytes, found {info.st_size}"
        digest = hashlib.sha256()
        with path.open("rb") as stream:
            for block in iter(lambda: stream.read(65536), b""):
                digest.update(block)
        if digest.hexdigest() != expected:
            return "SHA-256 mismatch"
    except FileNotFoundError:
        return "missing file"
    except OSError as error:
        return f"cannot read file ({error.strerror})"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="folder with weights.bin, decoder.bin and yomi.bin")
    directory = parser.parse_args().directory
    try:
        if not directory.is_dir():
            parser.error("expected an existing model directory")
    except OSError as error:
        parser.error(f"cannot access the model directory ({error.strerror})")
    failed = False
    for name, (size, expected) in MODELS.items():
        error = check(directory / name, size, expected)
        if error:
            print(f"{name}: {error}", file=sys.stderr)
            failed = True
        else:
            print(f"{name}: OK")
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
