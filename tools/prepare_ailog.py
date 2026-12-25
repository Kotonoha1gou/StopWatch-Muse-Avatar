#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Rebuild the three r10 StopWatch model partitions from pinned AILog and chibi-yomi inputs."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import urllib.request

from check_models import MODELS, check

ROOT = Path(__file__).resolve().parents[1]
INPUTS = json.loads((ROOT/"tests/models.json").read_text(encoding="utf-8"))
SIZES = {"model.safetensors": 18149356, "ailog-distill.bin": 375104, "words.tsv": 193974, "yomi.gguf": 6764960}
TOOLS = {
    "pack_model.py": "74706d31a0d72f8dc26cd7f1badc1766b3d058fcdd8a052136c2c97ce029cb23",
    "phase.py": "2ae9b95bd3a6a11fd0bf8742f90e2ecfbeb337ab39fe1e4b4c500e40b267067e",
    "layouts.py": "97d714c9049079fa228a2a83c7db88916af66c25986b88cb7e910256fc415393",
    "quantize.py": "c0fe67143fb3cf1ebbfbcdf06e3bfb586a413d4f734f657a9166f8c3e14df61b",
    "pack_yomi.py": "e352819d17ec84d9c28e6b31d70cecd05ae3835b5f64b6c7ff6141e23ac22e23",
}


def build(upstream, original, output):
    if os.path.lexists(output):
        raise ValueError("use a new --out folder")
    if output.resolve().is_relative_to(ROOT):
        raise ValueError("save the output outside the source tree")
    with tempfile.TemporaryDirectory(dir=output.parent) as stage:
        here = Path(stage)
        work = here/"work"
        work.mkdir()
        for name, expected in TOOLS.items():
            data = (upstream/"tools"/name).read_bytes()
            if hashlib.sha256(data).hexdigest() != expected:
                raise ValueError(f"wrong upstream script: {name}")
            (here/name).write_bytes(data)
        for name, size in SIZES.items():
            target = work/name
            source = INPUTS[name]
            if original is None:
                with urllib.request.urlopen(source["url"], timeout=90) as stream:
                    target.write_bytes(stream.read(size+1))
            else:
                shutil.copyfile(original/name, target)
            error = check(target, size, source["sha256"])
            if error:
                raise ValueError(f"{name}: {error}")
        # The StopWatch port maps expanded W8 weights and P4-format packed yomi.
        # No demo UI, fonts, training scripts or device are involved.
        call = """from pathlib import Path
import runpy
w = Path('work')
runpy.run_path('quantize.py')['pack']((w/'model.safetensors').read_bytes(), w)
(w/'tts.raw').write_bytes(runpy.run_path('pack_model.py')['expand'](w))
(w/'phase.inc').write_text(runpy.run_path('phase.py')['phase'](.85))
runpy.run_path('pack_yomi.py')
(w/'p4').mkdir()
(w/'yomi_layout.h').rename(w/'p4/yomi_layout.h')
runpy.run_path('layouts.py')['pack_p4'](w)
(w/'p4/yomi_layout.h').rename(w/'yomi_layout.h')
"""
        subprocess.run([sys.executable, "-I", "-c", call], check=True, cwd=here)
        subprocess.run([sys.executable, "-I", ROOT/"tools/trim.py",
                        work/"layout.h", work/"tts.raw", work/"weights.bin"], check=True)
        (work/"ailog-distill.bin").rename(work/"decoder.bin")
        for name, (size, digest) in MODELS.items():
            error = check(work/name, size, digest)
            if error:
                raise ValueError(f"{name}: {error}")
        for name in ("layout.h", "yomi_layout.h", "phase.inc"):
            if (work/name).read_text() != (ROOT/"source/chibi_tts/gen"/name).read_text():
                raise ValueError(f"firmware layout mismatch: {name}")
        output.mkdir(mode=0o700)
        (output/".gitignore").write_text("*\n")
        for name in MODELS:
            (work/name).replace(output/name)
            (output/name).chmod(0o600)
            print(f"{name}: verified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--upstream", type=Path, required=True, help="chibi-tts-esp32 checkout at 93ee60c")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--input", type=Path, help="offline folder with the four pinned inputs")
    group.add_argument("--download", action="store_true", help="fetch pinned inputs from Hugging Face")
    parser.add_argument("--out", type=Path, required=True, help="new output folder outside this source tree")
    args = parser.parse_args()
    try:
        build(args.upstream, args.input, args.out)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
