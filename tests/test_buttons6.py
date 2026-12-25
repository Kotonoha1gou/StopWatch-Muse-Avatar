#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Host-only StopWatch r6 button tests. No board or network access.

Run beside board6buttons.c or under a kit's tests/. An optional first
argument selects the board source after applying the firmware patch.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
MARKER = '// KotoBox r6. The SDK serializes poll_buttons()'


def section():
    path = Path(sys.argv[1]) if len(sys.argv) > 1 else HERE/'board6buttons.c'
    if path.is_file():
        source = path.read_text(encoding='utf-8')
    else:
        patch = (HERE.parent/'source/muse.patch').read_text(encoding='utf-8')
        source = '\n'.join(line[1:] for line in patch.splitlines() if line.startswith((' ', '+')))
    at = source.index(MARKER)
    start = source.rindex('#if CONFIG_MUSE_BOARD_M5STACK_STOPWATCH', 0, at)
    end = source.index('\n}', source.index('return talk | speaker | poll_power_button();', at))
    return source[start:end+2]


PRE = r'''
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <assert.h>
#include <string.h>
#define CONFIG_MUSE_BOARD_M5STACK_STOPWATCH 1
#define SAKURA_IMU
#define MUSE_BTN_TALK_PRESS 1u
#define MUSE_BTN_TALK_RELEASE 2u
#define MUSE_BTN_SPEAKER_PRESS (1u<<13)
#define MUSE_BTN_SPEAKER_RELEASE (2u<<13)
#define MUSE_BTN_POWER_PRESS (1u<<4)
#define MUSE_BTN_POWER_RELEASE (1u<<5)
#define MUSE_BTN_POWER_LONG (1u<<6)
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(m) do { assert(!*(m)); *(m)=1; } while (0)
#define taskEXIT_CRITICAL(m) do { assert(*(m)); *(m)=0; } while (0)
typedef struct {
    unsigned gpio;
    bool active_high, pressed, held_at_init;
    uint8_t stable;
    uint32_t up_seq;
} muse_gpio_button_t;
static muse_gpio_button_t s_talk={.gpio=YELLOW_TALKS?2:1},s_speaker={.gpio=YELLOW_TALKS?1:2};
static unsigned raw,power_ev,power_calls,imu_calls,seen_calls,wakes,pokes,polls;
static int64_t now_us;
static bool asleep;
static int64_t esp_timer_get_time(void){return now_us;}
static int gpio_get_level(unsigned gpio){assert(gpio==1||gpio==2);return !(raw & gpio);}
static unsigned muse_input_press_seen_for(unsigned events){++seen_calls;return events;}
static void muse_input_wake(const char *why);
static unsigned poll_power_button(void);
static void accel_tick(void);
// Same sample / debounce behaviour as muse_board.c, with no pairing or GPIO driver.
static unsigned muse_gpio_button_poll(muse_gpio_button_t *b){
    bool down=gpio_get_level(b->gpio)==b->active_high;
    if(down==b->pressed){b->stable=0;return 0;}
    if(++b->stable<3 && !(down && asleep))return 0;
    b->stable=0;
    b->pressed=down;
    bool boot=b->held_at_init;
    b->held_at_init=false;
    return down ? MUSE_BTN_TALK_PRESS : boot ? 0 : MUSE_BTN_TALK_RELEASE;
}
'''

TEST = r'''
static void muse_input_wake(const char *why){
    assert(!s_timer_lock && !strcmp(why,"stopwatch"));
    if(asleep)++wakes;
    asleep=false;
    ++pokes;
}
static unsigned poll_power_button(void){assert(!s_timer_lock);++power_calls;return power_ev;}
static void accel_tick(void){assert(!s_timer_lock);++imu_calls;}
enum { BLUE=1, YELLOW=2 };
static unsigned tick(int64_t ms,unsigned keys){
    raw=keys;now_us=ms*1000+999;
    unsigned e=poll_buttons();
    ++polls;
    assert(power_calls==polls && imu_calls==polls && seen_calls==2*polls && !s_timer_lock);
    return e;
}
static unsigned edge(int64_t t,unsigned keys){
    assert(!tick(t,keys));
    assert(!tick(t+10,keys));
    return tick(t+20,keys);
}
static void expect(int kind,int64_t ms){
    int k=0;int64_t t=-1;
    assert(sakura_next_button(&k,&t)&&k==kind&&t==ms&&!s_timer_lock);
}
static void empty(void){
    int k=0;int64_t t=-1;assert(!sakura_next_button(&k,&t)&&!s_timer_lock);
}
static const unsigned blue=YELLOW_TALKS?MUSE_BTN_SPEAKER_PRESS:MUSE_BTN_TALK_PRESS;
static const unsigned yellow=YELLOW_TALKS?MUSE_BTN_TALK_PRESS:MUSE_BTN_SPEAKER_PRESS;
int main(void){
    // Normal Muse controls, boot hold, and a press owned by Muse on entry.
    s_talk.pressed=s_talk.held_at_init=true;
    assert(!edge(0,0));
    assert(edge(30,BLUE)==blue);
    assert(edge(60,0)==(blue<<1));
    assert(edge(90,YELLOW)==yellow);
    assert(edge(120,0)==(yellow<<1));
    assert(edge(150,BLUE)==blue);
    sakura_timer_capture(true);
    assert(edge(180,0)==(blue<<1));
    empty();
    // A bounce clears the pending timestamp. Two taps between UI frames
    // keep both original times. Invalid output pointers do not consume data.
    assert(!tick(210,BLUE));assert(!tick(220,0));
    assert(!edge(230,BLUE));assert(!edge(260,0));
    assert(!edge(290,BLUE));assert(!edge(320,0));
    sakura_timer_capture(true);
    int k=0;int64_t ms=0;
    assert(!sakura_next_button(NULL,&ms)&&!sakura_next_button(&k,NULL));
    expect(1,230);expect(1,290);empty();assert(pokes==2);
    // Yellow: issue the long action once, only after a full second held.
    assert(!edge(400,YELLOW));expect(2,400);
    assert(!tick(1399,YELLOW));empty();
    assert(!tick(1400,YELLOW));expect(3,1400);
    assert(!tick(3400,YELLOW));empty();
    assert(!edge(3420,0));
    assert(!edge(3500,YELLOW));expect(2,3500);
    assert(!edge(4499,0));empty(); // release starts 1 ms short of long
    // A page exit discards unconsumed events, including while keys stay down.
    assert(!edge(4600,BLUE|YELLOW));
    sakura_timer_capture(false);empty();
    assert(!tick(5800,BLUE|YELLOW));assert(!edge(5830,0));empty();
    assert(edge(5860,BLUE)==blue);assert(edge(5890,0)==(blue<<1));
    // Exit mid-debounce, then re-enter while the key is still held.
    sakura_timer_capture(true);
    assert(!tick(6000,BLUE));sakura_timer_capture(false);
    assert(!tick(6010,BLUE));assert(!tick(6020,BLUE));
    sakura_timer_capture(true);assert(!tick(6030,BLUE));assert(!edge(6040,0));empty();
    // A press between the last poll and exit must not start PTT.
    raw=BLUE;sakura_timer_capture(false);
    assert(!edge(6100,BLUE));assert(!edge(6130,0));
    // An unsettled key already down on entry is not a fresh timer press.
    raw=YELLOW;sakura_timer_capture(true);
    assert(!edge(6200,YELLOW));assert(!tick(7400,YELLOW));assert(!edge(7420,0));empty();
    // An unconfirmed edge on exit followed by three up samples must re-arm.
    assert(!tick(7500,BLUE));sakura_timer_capture(false);assert(!edge(7510,0));
    assert(edge(7550,BLUE)==blue);assert(edge(7580,0)==(blue<<1));
    // Red always passes, including combined and long-press reports.
    sakura_timer_capture(true);
    power_ev=MUSE_BTN_POWER_PRESS|MUSE_BTN_POWER_RELEASE;
    assert(tick(7700,BLUE)==power_ev);
    power_ev=MUSE_BTN_POWER_LONG;
    assert(tick(7710,BLUE)==power_ev);assert(tick(7720,BLUE)==power_ev);
    power_ev=0;assert(!edge(7730,0));expect(1,7700);empty();
    // A dark timer wakes and records on the first sample. Other screens
    // retain the SDK's normal wake path. A blue hold never autorepeats.
    asleep=true;assert(!tick(8000,BLUE));assert(wakes==1 && !asleep);
    expect(1,8000);assert(!tick(10000,BLUE));assert(!edge(10010,0));empty();
    asleep=true;assert(!tick(10100,YELLOW));expect(2,10100);
    assert(!tick(11100,YELLOW));expect(3,11100);
    assert(!edge(11110,0));assert(wakes==2);
    sakura_timer_capture(false);
    asleep=true;assert(tick(11200,BLUE)==blue && wakes==2);asleep=false;
    assert(edge(11210,0)==(blue<<1));
    // Simultaneous keys stay local and preserve separate gestures.
    sakura_timer_capture(true);
    assert(!edge(11300,BLUE|YELLOW));
    expect(YELLOW_TALKS?2:1,11300);expect(YELLOW_TALKS?1:2,11300);
    assert(!edge(11330,YELLOW));assert(!tick(12300,YELLOW));expect(3,12300);
    assert(!edge(12310,0));empty();
    // The queue wraps without merging taps, even well beyond 32-bit ms.
    const int64_t t=INT64_C(5000000000);
    for(int i=0;i<32;i++){
        assert(!edge(t+60*i,i%2?YELLOW:BLUE));assert(!edge(t+60*i+30,0));
    }
    assert(!edge(t+2000,YELLOW)); // full: suppressed without leaking a release
    for(int i=0;i<32;i++)expect(i%2?2:1,t+60*i);
    assert(!tick(t+3100,YELLOW));assert(!edge(t+3110,0));empty();
    assert(!edge(t+3200,BLUE));expect(1,t+3200);assert(!edge(t+3230,0));empty();
    printf("PASS buttons blue=%s, %u polls, capture transitions, release, hold, FIFO, wake, PMIC and IMU\n",
           YELLOW_TALKS?"speaker":"talk",polls);
    return 0;
}
'''

if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        (folder/'muse_input.h').write_text('')
        src = folder/'buttons.c'
        src.write_text(PRE + section() + TEST, encoding='utf-8')
        for yellow_talks in (0,1):
            exe = folder/'buttons'
            subprocess.run([os.getenv('CC', 'clang'), '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            f'-DYELLOW_TALKS={yellow_talks}', str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
