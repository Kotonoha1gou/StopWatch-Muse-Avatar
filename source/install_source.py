#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Install the StopWatch-only variant into a disposable c1e974ef SDK tree."""
import sys,hashlib,json,shutil,subprocess,os
from pathlib import Path
source=Path(__file__).resolve().parent
if len(sys.argv)!=2: raise SystemExit('install_source.py /path/to/fresh/muse-gadget-sdk/esp32')
dst=Path(sys.argv[1]).resolve()
for name,sha in json.loads((source/'pins.json').read_text()).items():
    if hashlib.sha256((dst/name).read_bytes()).hexdigest()!=sha:
        raise SystemExit('Wrong SDK or locally modified file: '+name)
files={'avatar':'components/muse','chibi_provider.cpp':'components/muse','chibi_provider.h':'components/muse','partitions_stopwatch.csv':'.','sdkconfig.stopwatch-chibi':'devices','chibi_tts':'components'}
for name,folder in files.items():
    if (dst/folder/name).exists(): raise SystemExit('Already present: '+name)
custom=os.getenv("STOPWATCH_ART_DIR")
if custom:
    art=Path(custom).expanduser().resolve()
    pictures=['sakuramochi_sprites.h','badge_data.h']
    for item in pictures:
        if not (art/item).is_file():raise SystemExit("Missing custom image header: "+item)
for option in (['--check'],[]):
    subprocess.run(['git','apply','--whitespace=error',*option,str(source/'muse.patch')],cwd=dst,check=True,env={**os.environ,'GIT_CEILING_DIRECTORIES':str(dst.parent)})
for name,folder in files.items():
    (shutil.copytree if (source/name).is_dir() else shutil.copyfile)(source/name,dst/folder/name)
if custom:
    for item in pictures:shutil.copyfile(art/item,dst/'components/muse/avatar'/item)
print('Ready for the StopWatch build only.')
print("To change the avatar use STOPWATCH_ART_DIR with build.sh.")
