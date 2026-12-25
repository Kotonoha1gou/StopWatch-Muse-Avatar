#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Exercise board key routing and real UI together on a host with a fake clock."""
import os, subprocess, sys, tempfile
from pathlib import Path
import test_buttons6 as b

if len(sys.argv) != 2:
    raise SystemExit('Pass the path to components/muse/boards/board_m5stack_stopwatch.c')
sdk_muse = Path(sys.argv[1]).resolve().parents[1]
avatar = Path(__file__).resolve().parents[1] / 'source' / 'avatar'
test = r"""
#include "muse_pixel.c"
bool sakura_shake(bool active){(void)active;return false;}
bool sakura_accel(bool on,int*x,int*y,int*z){*x=*y=*z=0;return on;}
const uint8_t *sakura_badge(int slot){(void)slot;return NULL;}
uint32_t sakura_badge_version(void){return 0;}
static void redraw(int64_t ms){sakura_update(true,ms,1735689600);}
int main(void){
    sakura_hit(233,233,true,50); sakura_hit(350,313,false,150);
    assert(ks.page==KS_TIMER);
    assert(!edge(300,BLUE)); assert(!edge(340,0));
    redraw(390); assert(ks.running && ks.since==300);
    assert(!edge(620,YELLOW)); redraw(660);
    assert(ks.lap==320 && ks.laps==1);
    // Hold yellow through a blue stop and check the stored lap survives.
    assert(!edge(990,YELLOW|BLUE)); assert(!edge(1040,YELLOW));
    assert(!tick(1620,YELLOW)); redraw(1650);
    assert(!ks.running && ks.display==690 && ks.lap==320);
    assert(!edge(1660,0)); assert(!edge(1750,YELLOW));
    assert(!tick(2750,YELLOW)); redraw(2800);
    assert(!ks.display && !ks.laps);
    assert(!edge(2810,0)); assert(!edge(3000,BLUE)); assert(!edge(3040,0));
    redraw(3100); assert(ks.running);
    asleep=true; sakura_dark();
    assert(!tick(74063,BLUE)); assert(!asleep && wakes==1);
    redraw(74110); assert(!ks.running && ks.display==71063);
    // Return while still holding the stop key. The next fresh press goes to Muse.
    sakura_hit(233,390,false,74120); assert(ks.page==KS_MENU);
    assert(!edge(74130,BLUE));assert(!edge(74180,0));
    assert(edge(74400,BLUE)==(YELLOW_TALKS?MUSE_BTN_SPEAKER_PRESS:MUSE_BTN_TALK_PRESS));
    assert(edge(74460,0)==(YELLOW_TALKS?MUSE_BTN_SPEAKER_RELEASE:MUSE_BTN_TALK_RELEASE));
    assert(edge(74500,YELLOW)==(YELLOW_TALKS?MUSE_BTN_TALK_PRESS:MUSE_BTN_SPEAKER_PRESS));
    puts("PASS physical keys -> measurement -> sleep/stop -> fresh Muse press");
    return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    out = Path(tmp)
    (out/'muse_input.h').write_text('')
    src = out/'combined.c'
    src.write_text(b.PRE + b.section() + b.TEST.split('static void expect(')[0] + test)
    exe = out/'panel'
    for swapped in (0,1):
        subprocess.run([os.getenv('CC','clang'), '-std=gnu11', '-O1',
                        '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                        f'-DYELLOW_TALKS={swapped}', '-I'+str(out), '-I'+str(sdk_muse),
                        '-I'+str(avatar), str(src), '-o', str(exe), '-lm'],check=True)
        subprocess.run([str(exe)],check=True)
