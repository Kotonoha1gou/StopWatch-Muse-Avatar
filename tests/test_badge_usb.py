#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Offline only. Exercise badge_usb.py against the exact firmware protocol with mock I/O."""
import ctypes as ct
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT))
import badge_usb as client

MOCK = r'''
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
int active, high, busy, failmalloc, denied, locked, too_small, failwrite;
int64_t ticks;
static const char *pcTaskGetName(void *_) { (void)_; return denied==1?"muse_input":"muse_serial"; }
static bool muse_console_host(void) { return denied!=2; }
static const struct app {const char *version;} apps[] = {{"1.0.0+gc1e974ef.robot10"},{"1.0.0+gc1e974ef.robot100"}};
static const struct app *esp_app_get_description(void) { return &apps[denied==3]; }
static int64_t esp_timer_get_time(void) { return ticks; }
static uint32_t esp_random(void) { static uint32_t id=0xFEEDBEEF; return id+=2; }
static size_t heap_caps_get_free_size(unsigned caps) {assert(caps==3);return too_small?320255:585784-58112*active;}
static void *heap_caps_malloc(size_t n, unsigned caps){
    assert(n==58112 && caps==3);
    if(failmalloc) return NULL;
    assert(++active<=4);
    if(active>high)high=active;
    return malloc(n);
}
static void heap_caps_free(void *p){
    assert(active-- > 0);
    for(int i=0;i<58112;i++)assert(!((uint8_t*)p)[i]);
    free(p);
}
static bool lock(int ms){assert(ms==500 && !locked); if(busy)return false;locked=1;return true;}
static void unlock(void){assert(locked);locked=0;}
static const struct board {bool(*display_lock)(int);void(*display_unlock)(void);} board={lock,unlock},*muse_board=&board;
static uint32_t esp_rom_crc32_le(uint32_t crc,const uint8_t *data,unsigned n){
    assert(n==58112); return (uint32_t)crc32(crc,data,n);
}
static char reply[128];
static bool muse_console_write(const char *data,size_t n){
    assert(!locked && n < sizeof(reply));
    if(failwrite) return false;
    memcpy(reply,data,n);reply[n]=0;
    return true;
}
'''
END = r'''
const char *send_command(const char *p){
    assert(strlen(p)<1024);
    reply[0]=0;
    badge_command(p);
    assert(!locked);
    return reply;
}
void finish(void){
    badge_drop();
    for(int i=0;i<3;i++)if(badge_slots[i]){
        memset(badge_slots[i],0,BADGE_LEN);
        heap_caps_free(badge_slots[i]);
    }
    assert(!active);
}
'''

RENDER_STUBS = r'''
static const uint16_t bird_rgb[256*256];
static const uint8_t link_modules[45*45];
static struct { int slot; } ks;
#define ks_label(...) ((void)0)
#define ks_disk(...) ((void)0)
'''
RENDER_TEST = r'''
// Verify the exact production scanline renderer, including split rectangles.
void check_pixels(int slot) {
    static uint16_t out[240*240];
    const uint8_t *p=sakura_badge(slot);
    assert(p);
    ks.slot=slot;
    memset(out,0,sizeof(out));
    for (int y=0; y<240; y+=16) {
        for (int x=0; x<240; x+=60) {
            KSArea region={out+y*240+x,240,113+x,113+x+59,113+y,113+y+15};
            ks_card(&region);
        }
    }
    for (unsigned i=0; i<240*240; ++i) {
        unsigned entry=2*p[512+i];
        assert(out[i]==(p[entry] | p[entry+1]<<8));
    }
}
'''


def load_firmware(tmp):
    patch = (ROOT / 'source' / 'muse.patch').read_text(encoding='utf-8')
    text = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith('+'))
    assert text.count('// KotoBox USB badges.') == text.count('// End KotoBox USB badges.') == 1
    section = text[text.index('// KotoBox USB badges.'):text.index('// End KotoBox USB badges.')]
    ui = (ROOT/'source'/'avatar'/'sakura_screen.inc').read_text(encoding='utf-8')
    area = ui[ui.index('typedef struct { uint16_t *p;'):ui.index('static inline void ks_box(')]
    card = ui[ui.index('static void ks_card('):ui.index('static void ks_imu(')]
    cfile, shared = tmp/'mock.c', tmp/'mock.so'
    cfile.write_text(MOCK + section + END + RENDER_STUBS + area + card + RENDER_TEST, encoding='utf-8')
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fPIC', '-O2',
                    '-dynamiclib' if sys.platform == 'darwin' else '-shared',
                    str(cfile), '-o', str(shared), '-lz'], check=True)
    lib = ct.CDLL(str(shared))
    lib.send_command.argtypes = [ct.c_char_p]
    lib.send_command.restype = ct.c_char_p
    lib.sakura_badge.argtypes = [ct.c_int]
    lib.sakura_badge.restype = ct.c_void_p
    lib.sakura_badge_version.restype = ct.c_uint32
    lib.check_pixels.argtypes = [ct.c_int]
    lib.check_pixels.restype = None
    lib.finish.restype = None
    return lib


class Wire:
    def __init__(self, lib):
        self.lib = lib
        self.writes = 0
        self.version = client.FIRMWARE
        self.corrupt = False
        self.lose_begin_ack = False
        self.aborts = 0

    def write(self, frame):
        assert frame.startswith(b'>') and frame.endswith(b'\n') and frame.count(b'\n') == 1 and len(frame)<1024
        self.writes += 1
        if frame == b'>version\n':
            raw = b'@version ' + self.version + b'\r\n'
        else:
            assert frame.startswith(b'>B5')
            if self.corrupt and frame[12:15]==b'D7F':
                frame=frame[:-2]+(b'F' if frame[-2]!=70 else b'0')+b'\n'
            raw = self.lib.send_command(frame[1:-1])
            if frame[12:13] == b'X':
                self.aborts += 1
            if self.lose_begin_ack and frame[12:13] == b'B':
                assert b' OK 0' in raw
                self.lose_begin_ack = False
                raise client.BadgeError('lost ACK')
        self.lines=[b'unrelated private device log\n']+raw.splitlines(keepends=True)
        return len(frame)

    def read_until(self, sep, size):
        assert sep==b'\n' and size==256 and self.lines, 'unexpected timeout'
        return self.lines.pop(0)


def reject(func, *args):
    try:
        func(*args)
    except client.BadgeError as exc:
        assert 'private' not in str(exc)
    else:
        raise AssertionError('unexpected acceptance')


def check(lib):
    metric=lambda key:ct.c_int.in_dll(lib,key)
    data=bytes(range(256))*227
    other=bytes(reversed(data))
    assert len(data)==client.SIZE
    usb=Wire(lib)
    real=SimpleNamespace(device='/dev/cu.usbmodem101',vid=0x303A,pid=0x1001)
    twin=SimpleNamespace(device='/dev/cu.usbmodem101'+'-other',vid=real.vid,pid=real.pid)
    assert client.require_usb([real]) == real.device
    another = SimpleNamespace(device='/dev/cu.usbmodem3101',vid=real.vid,pid=real.pid)
    assert client.require_usb([another]) == another.device
    reject(client.require_usb,[another],real.device)
    reject(client.require_usb,[real,another])
    client.require_usb([real,SimpleNamespace(device='other',vid=None,pid=None)])
    for bad in ([], [real,real], [SimpleNamespace(device='/dev/cu.usbmodem101',vid=0,pid=0x1001)],
                [twin], [real,twin], [twin,real]):
        reject(client.require_usb,bad)
    for bad in (data[:-1],data+b'0'):
        reject(client.transfer,usb,'put',1,bad)
    for i in (0,4,-1,True):
        reject(client.transfer,usb,'put',i,data)
    assert usb.writes==0
    usb.version+=b'0'
    reject(client.transfer,usb,'put',1,data)
    assert usb.writes==1
    usb.version=client.FIRMWARE
    for i in (1,2,3):
        metric('denied').value=i
        assert not lib.send_command(b'B5?')
    metric('denied').value=0
    assert client.transfer(usb,'status')==0
    usb.lose_begin_ack=True
    reject(client.transfer,usb,'put',1,data)
    assert usb.aborts==1 and metric('active').value==0
    token=lib.send_command(b'B5?').strip().split()[-1]
    metric('failwrite').value=1
    assert not lib.send_command(b'B5='+token+b'B100000000')
    metric('failwrite').value=0
    assert metric('active').value==0 and not lib.send_command(b'B5='+token+b'C1')
    for i in (0,1,2,3,4,-1,2147483647,-2147483648):
        assert not lib.sakura_badge(i)
    for i in (1,2,3):
        assert client.transfer(usb,'put',i,data)==(1<<i)-1
        assert ct.string_at(lib.sakura_badge(i),client.SIZE)==data
        lib.check_pixels(i)
    p=lib.sakura_badge(1)
    assert lib.sakura_badge_version()==3
    for key in ('busy','failmalloc','too_small'):
        metric(key).value=1
        reject(client.transfer,usb,'put',1,other)
        metric(key).value=0
        assert metric('active').value==3 and lib.sakura_badge_version()==3
    usb.corrupt=True
    reject(client.transfer,usb,'put',1,other)
    usb.corrupt=False
    assert lib.sakura_badge(1)==p and ct.string_at(p,client.SIZE)==data
    def begin():
        token=lib.send_command(b'B5?').strip().split()[-1]
        pre=b'B5='+token
        assert b' OK 0' in lib.send_command(pre+b'B100000000')
        return pre
    for invalid in (b'E',b'D00FF',b'D01'+b'00'*454,b'D00'+b'FF'*453+b'G0',b'D80'+b'00'*454):
        assert b' INVALID' in lib.send_command(begin()+invalid)
        assert metric('active').value==3
    stale=begin()
    assert not lib.send_command(b'B5=00000000C1')
    assert client.transfer(usb,'status')==7 and metric('active').value==3
    assert not lib.send_command(stale+b'C1')
    pre=begin()
    ct.c_int64.in_dll(lib,'ticks').value += 15000001
    assert b' EXPIRED' in lib.send_command(pre+b'E')
    assert lib.sakura_badge_version()==3 and metric('active').value==3
    assert client.transfer(usb,'put',1,other)==7
    assert lib.sakura_badge(1)==p and ct.string_at(p,client.SIZE)==other
    lib.check_pixels(1)
    assert client.transfer(usb,'clear',1)==6 and not lib.sakura_badge(1)
    assert ct.string_at(p,client.SIZE)==bytes(client.SIZE)
    assert client.transfer(usb,'put',1,data)==7 and lib.sakura_badge(1)==p
    assert lib.sakura_badge_version()==6
    assert metric('active').value==3 and metric('high').value==4
    lib.finish()
    print('PASS offline USB, twin rejection, lost ACK cleanup, robot10 version and task guards, 3 slots, exact bytes, rendered RGB565 pixels, CRC, order, partial upload, timeout, clear, lock, memory guard and stable addresses')


if __name__=='__main__':
    with tempfile.TemporaryDirectory() as tmp:
        check(load_firmware(Path(tmp)))
