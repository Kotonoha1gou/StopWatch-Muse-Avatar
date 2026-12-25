#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the r10 provider mode and an actual chibi-yomi prediction on a host."""
from pathlib import Path
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "source/chibi_tts"
CORE = ENGINE / "core"

HARNESS = r"""
#include "tts.h"
#include "yomi.h"
#include "voice.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
static_assert(CHIBI_DISTILL && CHIBI_PHASE && chibi::MaxFrames == 224);
static std::vector<int8_t> load(const char *name, size_t size) {
    std::vector<int8_t> bytes(size);
    FILE *f = std::fopen(name, "rb");
    if (!f || std::fread(bytes.data(), 1, size, f) != size || std::fgetc(f) != EOF)
        std::exit(2);
    std::fclose(f);
    return bytes;
}
int main() {
    auto weights = load("work/weights.bin", chibi::WeightBytes);
    auto yomi = load("work/yomi.bin", 6822264);
    if (!chibi::yomi::initMapped(yomi.data(), int(yomi.size())) ||
        !chibi::init(weights.data()) || std::string(CHIBI_VOICE) != "あいろぐ") return 3;
    for (const char *text : {"焦らなくて大丈夫だよ。", "こんにちは。"}) {
        chibi::yomi::Reading reading{};
        if (!chibi::yomi::read(text, reading, false) || !reading.phones[0]) return 4;
        std::string kana;
        for (char c : std::string(reading.tokens))
            if (c != '\'' && c != '_' && c != '/') kana += c;
        std::printf("%s -> %s\n", text, kana.c_str());
    }
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("models", type=Path)
    args = parser.parse_args()
    subprocess.run([sys.executable, ROOT / "tools/check_models.py", args.models], check=True)
    provider = (ROOT / "source/chibi_provider.cpp").read_text(encoding="utf-8")
    calls = re.findall(r"chibi::yomi::read\(([^)]*)\)", provider)
    if calls != ["part, reading, false"]:
        raise RuntimeError("check r10 full reading mode in the provider")
    if "CHIBI_MAX_FRAMES=224" not in (ENGINE / "CMakeLists.txt").read_text():
        raise RuntimeError("wrong maximum duration")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "work").mkdir()
        for name in ("weights.bin", "decoder.bin", "yomi.bin"):
            shutil.copyfile(args.models / name, tmp / "work" / name)
        src, exe = tmp / "reading.cpp", tmp / "reading"
        src.write_text(HARNESS, encoding="utf-8")
        subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-O2",
                        "-DCHIBI_MAPPED", "-DCHIBI_YOMI", "-DCHIBI_MAX_FRAMES=224",
                        "-I", CORE, "-I", ENGINE / "gen", CORE / "tts.cpp",
                        CORE / "synth.cpp", src, "-lz", "-o", exe], cwd=tmp, check=True)
        result = subprocess.check_output([exe], cwd=tmp, encoding="utf-8")
        print(result, end="")
        if "焦らなくて大丈夫だよ。 -> アセラナクテ" not in result:
            raise RuntimeError("unexpected Japanese reading")
        print("PASS r10 reading, distilled decoder, 224-frame limit")


if __name__ == "__main__":
    main()
