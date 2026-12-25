#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Host-only test of the actual StopWatch BMI270 poller. No USB or SDK build."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent
BOARD = ROOT.parent / 'sdk-r6/esp32/components/muse/boards/board_m5stack_stopwatch.c'
if len(sys.argv) > 1:
    BOARD = Path(sys.argv[1]).resolve()
if not BOARD.is_file():
    raise SystemExit('Pass the path to the patched components/muse/boards/board_m5stack_stopwatch.c')
source = BOARD.read_text()

def part(start, end):
    a = source.index(start)
    b = source.index(end, a)
    return source[a:b]

MOCK = r"""
#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SAKURA_IMU
#define ESP_OK 0
#define ESP_FAIL (-1)
#define ESP_ERR_TIMEOUT (-2)
#define ESP_LOGW(...) ((void)0)
#define portMUX_INITIALIZER_UNLOCKED 0
typedef int portMUX_TYPE;
static int locked;
#define taskENTER_CRITICAL(m) do {assert(!locked && !*(m)); locked=1;} while (0)
#define taskEXIT_CRITICAL(m) do {assert(locked && !*(m)); locked=0;} while (0)
#define IMU_REG_CMD 0x7e
#define IMU_SOFT_RESET 0xb6
#define IOE_MOTOR 256
#define IOE_OUT 5
#define MOTOR_RETRY_US 20000
#define pdMS_TO_TICKS(t) (t)
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
typedef int esp_err_t;
typedef void *TimerHandle_t;
static int s_geom, s_ioe_lock=1, s_ioe=2, s_accel_dev=1;
static int bus, reads, resets, power, motor, timer, ready=1, fail_read;
static uint8_t cfg[328];
static int at;
static int16_t xyz[3];
static int64_t us=1000000;
static int64_t esp_timer_get_time(void) {return us;}
static int i2c_master_transmit(int dev, const uint8_t *p, size_t n, int ms) {
    assert(!locked);
    if(dev==s_ioe){assert(n==3 && ms==50);motor=0;return ESP_OK;}
    assert(dev==1 && ms==5);
    ++bus;
    switch(p[0]){
        case 0x7c: assert(n==2 && !p[1] && !power);break;
        case 0x59: assert(n==2); if(!p[1]){at=0;memset(cfg,0,sizeof(cfg));}else assert(at==328);break;
        case 0x5b: assert(n==3 && at==p[1]*2+p[2]*32);break;
        case 0x5e: assert(n>1 && n<=65 && at+n-1<=328);memcpy(cfg+at,p+1,n-1);at+=n-1;break;
        case 0x40: assert(n==3 && p[1]==0xa7 && p[2]==2);break;
        case 0x7d: assert(n==2 && p[1]==4);power=1;break;
        case 0x7e: assert(n==2 && p[1]==0xb6);power=0;resets++;break;
        default: assert(0);
    }
    return ESP_OK;
}
static int i2c_master_transmit_receive(int dev, const uint8_t *p, size_t n, uint8_t *b, size_t len, int ms){
    assert(!locked && n==1);
    if(dev==s_ioe){assert(len==2 && ms==50);b[0]=0;b[1]=motor;return ESP_OK;}
    assert(dev==1 && ms==5);
    ++bus;
    if(*p==0x21){assert(at==328 && len==1);*b=1;return ESP_OK;}
    assert(*p==3 && len==15 && power);
    if(fail_read){--fail_read;return ESP_FAIL;}
    ++reads;
    memset(b,0,len);
    b[0]=ready ? 0x80 : 0;
    for(int i=0;i<3;i++){
        b[9+i*2]=(uint8_t)xyz[i];
        b[10+i*2]=(uint8_t)((uint16_t)xyz[i]>>8);
    }
    return ESP_OK;
}
static int xSemaphoreTake(int lock,int wait){assert(lock==1 && !wait);return 1;}
static void xSemaphoreGive(int lock){assert(lock==1);}
static int ioe_set(int bit, bool on){assert(bit==256);motor=on;return ESP_OK;}
static void xTimerStop(void *h,int wait){assert(h && wait==20);}
static void *xTimerCreate(const char *name,int a,int b,void *c,void (*fn)(void*)){
    assert(name && a && !b && !c && fn);return &timer;
}
static int xTimerChangePeriod(void *h,int ms,int wait){assert(h && ms>0 && wait>=0);return pdPASS;}
static void send_sleep(void *p){assert(p);}
static void muse_lcd_bands_run(void (*fn)(void*),void *p){fn(p);}
static void vTaskDelay(int ms){assert(ms==120);}
"""

TESTS = r"""
enum { HIDDEN=0, DISPLAY=1, IDLE=2, BOTH=3, STALLED=4 };
static int mode, hits, frames, sx, sy, sz;
static bool valid;
/* Real key path every 10 ms, LVGL every 40 ms. Alternate callback order. */
static void tick(int x,int y,int z) {
    xyz[0]=x;xyz[1]=y;xyz[2]=z;
    if(!(frames%4) && mode!=STALLED){
        bool hit;
        if(frames%8) {
            hit=sakura_shake(mode&IDLE);
            valid=sakura_accel(mode&DISPLAY,&sx,&sy,&sz);
        } else {
            valid=sakura_accel(mode&DISPLAY,&sx,&sy,&sz);
            hit=sakura_shake(mode&IDLE);
        }
        if(hit) {
            assert(mode&IDLE);
            ++hits;
            assert(!sakura_shake(true));  /* one consumer, no duplicate */
        }
        if(!(mode&DISPLAY)) assert(!valid);
    }
    accel_tick();
    assert(!locked);
    ++frames;
    us+=10000;
}
static void still(int ms) {
    while(ms>0){tick(0,0,4096);ms-=10;}
}
static void shake(double hz,double g,int axis,int strokes){
    const double a=4096*g;
    for(int k=0;k*hz<strokes*100;k++) {
        double u=a*sin(6.283185307179586*k*hz/100.0);
        int v=(int)lround(u), d=(int)lround(u/sqrt(3.0));
        tick(axis==0?v:axis==3?d:0,axis==1?v:axis==3?-d:0,4096+(axis==2?v:axis==3?d:0));
    }
}
static void warm(void) {
    mode=HIDDEN;still(200);
    assert(!power);
    mode=IDLE;still(500);
    assert(power);
    assert(memcmp(cfg,accel_config,sizeof(cfg))==0);
    hits=0;
}
int main(void){
    setbuf(stdout,NULL);
    mode=IDLE;s_accel_dev=0;still(500);
    assert(!bus && !hits && !sakura_accel(true,&sx,&sy,&sz));
    s_accel_dev=1;mode=HIDDEN;still(500);assert(!bus);
    warm();assert(!hits && reads>5);
    int nreset=resets;
    mode=DISPLAY;still(250);
    assert(valid && sx==0 && sy==0 && sz==1000 && power && resets==nreset);
    shake(3,.65,1,3);still(200);assert(!hits);
    mode=BOTH;still(300);
    shake(3,.55,0,2);still(100);
    assert(hits==1 && valid && power && resets==nreset);
    shake(3,.65,0,2);still(100);assert(hits==1);
    mode=IDLE;still(1000);assert(power && !valid);
    mode=HIDDEN;still(100);
    assert(!power && resets==nreset+1);
    int oldbus=bus;
    still(1000);assert(bus==oldbus);
    puts("PASS shared leases, no sensor when hidden, display mg, single consumption, cooldown");
    still(1800);
    for(int axis=0;axis<4;axis++){
        for(int speed=0;speed<4;speed++){
            warm();
            double hz=2.2+0.6*speed;
            shake(hz,0.48,axis,2);still(100);
            if(hits!=1)fprintf(stderr,"unexpected hits=%d for axis=%d %.1f Hz\n",hits,axis,hz);
            assert(hits==1);
            still(1800);
        }
    }
    puts("PASS 16 two-cycle traces at 0.48 g, 2.2 to 4 Hz, three axes and diagonal");
    warm();
    /* Constant tilt, slow 360-degree turn, ordinary movement, knock,
       isolated swing, slow oscillation and high-frequency vibration. */
    for(int i=0;i<700;i++){
        double angle=6.283185307179586*i/700;
        tick((int)(4096*sin(angle)),(int)(4096*cos(angle)),0);
    }
    for(int i=0;i<250;i++)tick(2896,2896,0);
    still(1200);shake(3,.12,2,8);still(600);
    tick(16000,0,4096);still(600);
    shake(2.8,.65,0,1);still(600);
    shake(1,.62,1,4);still(600);
    shake(11,.7,1,16);still(600);assert(!hits);
    for(int i=0;i<300;i++)tick(i&1?32767:-32768,i&1?32767:-32768,i&1?32767:-32768);
    still(800);assert(!hits);
    puts("PASS tilt, drift, weak noise, knock, single swing, slow movement, rattle, extreme input");
    warm();
    buzz(450,100);assert(motor);
    shake(5,.8,1,2);buzz_off(s_buzz_timer);assert(!motor);
    shake(4,.8,1,1);still(600);assert(!hits);
    shake(3,.55,1,2);still(100);assert(hits==1);
    puts("PASS buzz suppression and recovery");
    still(1800);warm();
    shake(3,.6,0,1);mode=DISPLAY;still(80);
    mode=IDLE;shake(3,.6,0,1);still(500);assert(!hits);
    ready=0;still(150);ready=1;
    shake(3,.6,0,1);still(500);assert(!hits);
    ready=0;still(350);ready=1;still(500);assert(!hits && power);
    shake(3,.6,0,1);fail_read=1;still(100);shake(3,.6,0,1);still(500);assert(!hits && power);
    mode=STALLED;still(250);assert(!power);
    warm();panel_sleep(true);mode=STALLED;still(20);assert(!power);
    mode=IDLE;still(50);assert(!power);mode=HIDDEN;still(100);assert(!power && !hits);
    puts("PASS reset on inactive, stale input, I2C failure, display stall, panel sleep and cancelled startup");
    return 0;
}
"""
program = (MOCK +
           part('static TimerHandle_t s_buzz_timer;', '/* The codec driver switches') +
           part('#ifdef SAKURA_IMU\n/* The following 328 bytes', '/* Reads in a row that fail') +
           part('static void panel_sleep(bool sleep)', '/*\n * 3V3_L3B') + TESTS)
with tempfile.TemporaryDirectory() as temp:
    src = Path(temp)/'shake.c'
    exe = Path(temp)/'shake'
    src.write_text(program)
    subprocess.run([os.environ.get('CC','clang'),'-std=c11','-O1','-Wall','-Wextra','-Werror',
                    '-fsanitize=address,undefined','-fno-sanitize-recover=all',str(src),'-lm','-o',str(exe)],
                   cwd=temp,check=True)
    subprocess.run([str(exe)],cwd=temp,check=True)
