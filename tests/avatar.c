// StopWatch S3 bring-up. Compile against the SDK's unmodified header.
#include "muse_pixel.c"
#include "mock_panel.h"
#include <assert.h>
#include <stdio.h>
static uint16_t img[MUSE_PIXEL_MAX_PX*MUSE_PIXEL_MAX_PX];
int main(void){
    for(int i=0;i<SAK_FR_COUNT;i++){
        const sakura_frame_t *f=&SAKURA_FRAMES[i];
        assert(f->palette_count<=112);
        for(int j=0;j<4096;j++) assert(f->pixels[j]<=f->palette_count);
    }
    int sizes[]={64,128,160,200,240,320,466,512};
    int seen[SAK_FR_COUNT]={0};
    for(int mode=0; mode<MUSE_MODE_COUNT;mode++){
        for(int k=0;k<1000;k++){
            muse_pose_t p={.mode=mode,.t=k*.03f,.mode_t=k*.03f,.level=k%10>2?.5f:0,.happy=k>900?.8f:k>840?.25f:0};
            int ix=pick_frame(&p);
            assert(ix>=0 && ix<SAK_FR_COUNT); seen[ix]++;
            assert(ix<SAK_FR_HAPPY_F0); // even a reply that sets SDK happiness

            muse_pixel_render(&p);
            int w=sizes[k%(sizeof(sizes)/sizeof(sizes[0]))];
            muse_pixel_set_size(w);
            int y=k%w;
            muse_pixel_scale(img,w,0,w-1,y,y);
            for(int i=0;i<w;i++) {
                int j=(y*H/w)*W+i*W/w;
                assert(s_fb[j]<128);
                assert(muse_pixel_cell_rgb565(i*W/w,y*H/w)==s_pal[s_fb[j]]);
            }
        }
    }
    muse_pose_t pet={.mode=MUSE_MODE_IDLE,.t=101,.mode_t=25,.happy=1};
    ks.style=2;
    sakura_hit(233,233,false,1000);
    for(int dt=0;dt<1600;dt+=20){
        sakura_update(true,1000+dt,1735689600);
        int ix=pick_frame(&pet);
        assert(ix==(dt<880?SAK_FR_SPIN_F0+dt/110:SAK_FR_HAPPY_F0+(dt-880)/240));
        seen[ix]++;muse_pixel_render(&pet);
    }
    sakura_update(true,2600,1735689600);
    assert(s_touch_frame==-1 && pick_frame(&pet)<SAK_FR_HAPPY_F0);
    sakura_hit(233,233,false,3000);sakura_update(true,3100,1735689600);
    assert(s_touch_frame>=0);sakura_update(false,3110,1735689600);
    assert(s_touch_frame==-1 && pick_frame(&pet)<SAK_FR_HAPPY_F0);
    ks=(SakuraPanel){.style=1,.hour=-1,.minute=-1};
    int n=0;for(int i=0;i<SAK_FR_COUNT;i++) n+=seen[i]!=0;
    printf("%d of %d frame IDs checked\n",n,SAK_FR_COUNT);
    assert(n==41);
    muse_pose_t rest={.mode=MUSE_MODE_IDLE,.t=200,.mode_t=180};
    for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++){
        int w=sizes[i];
        muse_pixel_set_size(w);
        for(int offset=0;offset<12;offset++){
            rest.t+=.2f;
            muse_pixel_render(&rest);
            muse_pixel_scale(img,w,0,w-1,0,w-1);
            for(int j=0;j<W*H;j++) assert(s_fb[j]<128);
        }
    }
    const time_t utc=1735689600+15*3600+19*60;
    assert(!sakura_update(true,0,0) && !sakura_update(true,9999,0));
    assert(sakura_update(true,10000,0)==2 && ks.page==KS_CLOCK && ks.style==1 && ks.hour==-1);
    assert(sakura_update(true,10020,utc)==2 && ks.hour==0 && ks.minute==19);
    for(int minute=0;minute<1440;minute++){
        sakura_update(true,10100+minute,utc-19*60+minute*60);
        assert(ks.hour==minute/60 && ks.minute==minute%60);
    }
    for(int style=0;style<3;style++){
        sakura_hit(233,233,false,13000);
        assert(ks.page==KS_MENU);
        sakura_hit(233,112+60*style,false,13200);
        sakura_update(true,13300,utc);
        assert(ks.style==style && ks.page==(style==2?KS_FACE:KS_CLOCK));
    }
    assert(!sakura_update(true,200000,utc)); // no old 180s clock in pet-only mode
    sakura_hit(233,233,true,200300);
    sakura_hit(111,313,false,200600);
    assert(ks.page==KS_CARD && ks.slot==1);
    sakura_hit(180,240,false,201000); assert(ks.slot==2);
    sakura_hit(180,240,false,201300); assert(ks.slot==1);
    sakura_hit(220,425,false,201500); assert(ks.page==KS_MENU);
    sakura_hit(233,313,false,201800);
    sakura_update(true,201840,utc); assert(ks.page==KS_IMU && mock_accel_active && ks.ax==292);
    assert(!sakura_update(false,202000,utc) && !mock_accel_active && ks.page==KS_FACE);
    sakura_hit(233,233,true,202500);
    sakura_hit(350,313,false,203000); assert(ks.page==KS_TIMER);
    sakura_hit(310,313,false,203500); assert(ks.running);
    sakura_hit(140,313,false,205030); assert(ks.laps==1 && ks.lap==1530);
    assert(!sakura_update(false,208000,utc)); // voice or sleep
    assert(ks.running && ks_elapsed(213000)==9500);
    sakura_hit(233,233,true,213500); sakura_hit(350,313,false,214000);
    sakura_hit(310,313,false,214510); assert(!ks.running && ks.accumulated==11010);
    sakura_hit(140,313,false,215100); assert(!ks.laps && !ks.accumulated);
    sakura_hit(230,230,true,216000);
    sakura_hit(233,233,true,217000); sakura_hit(233,172,false,218000);
    assert(ks.style==1 && ks.page==KS_CLOCK);
    assert(!sakura_update(false,220000,utc));
    assert(!sakura_update(true,229999,utc) && sakura_update(true,230000,utc)==2);
    assert(mock_shake_active);
    sakura_hit(236,396,false,230010);
    assert(sakura_update(true,230020,utc)==2 && ks.page==KS_CLOCK && s_touch_frame==SAK_FR_SPIN_F0);
    assert(!mock_shake_active);
    sakura_update(true,231610,utc);
    assert(ks.page==KS_CLOCK && s_touch_frame==-1 && mock_shake_active);
    sakura_hit(228,174,false,231640);assert(ks.page==KS_MENU);
    sakura_hit(233,172,false,231660);assert(ks.page==KS_CLOCK);
    printf("PASS no reply spin, touch spin and smile, clock pet hit area, interruption\n");
    mock_wow=true;
    assert(sakura_update(true,232080,utc)==2 && ks.page==KS_WOW);
    for(int n=1;n<46;n++){
        sakura_update(true,232080+n*40,utc);assert(ks.page==KS_WOW);
        sakura_draw(img,466,0,465,0,465);
        assert(!mock_shake_active && !mock_accel_active);
    }
    sakura_update(true,233920,utc);
    assert(ks.page==KS_CLOCK && !mock_shake_active && !mock_timer_active);
    sakura_hit(233,233,false,234000); sakura_hit(233,112,false,234100);
    sakura_update(true,240000,utc);
    assert(!mock_shake_active && ks.style==0);
    sakura_hit(233,233,false,240200); sakura_hit(233,232,false,240400);
    assert(!sakura_update(true,242000,utc) && mock_shake_active);
    mock_wow=true;
    sakura_update(true,242100,utc);assert(ks.page==KS_WOW);
    assert(!sakura_update(false,242160,utc) && !mock_shake_active);
    sakura_hit(233,233,true,243000); sakura_hit(350,313,false,243300);
    assert(mock_timer_active && ks.page==KS_TIMER);
    #define KEY(code,time) do {pending_button=(code); pressed_ms=(time); sakura_update(true,(time)+70,utc);assert(!pending_button);}while(0)
    KEY(1,244000);assert(ks.running && !mock_shake_active);
    KEY(2,244987);assert(ks.lap==987 && ks.laps==1);
    sakura_dark();assert(mock_timer_active && !mock_shake_active && !mock_accel_active);
    KEY(1,245276);assert(!ks.running && ks.display==1276);
    KEY(3,245987);assert(ks.display==1276); // old lap still held
    KEY(2,246500);assert(ks.display==1276);
    KEY(3,247500);assert(!ks.display && !ks.laps);
    KEY(1,248000);KEY(1,249305);assert(ks.display==1305);
    KEY(2,250000);KEY(1,250200);KEY(1,250500);KEY(3,251000);
    assert(ks.display==1605);
    sakura_hit(230,390,false,252000);
    assert(ks.page==KS_MENU && !mock_timer_active);
    sakura_dark();assert(ks.page==KS_FACE && !mock_shake_active && !mock_timer_active);
    printf("PASS stopwatch keys, lap-then-stop, long hold, wake, both avatar modes, clock-only suppression, interruption\n");
    printf("PASS 8 sizes, 1440 JST minutes, 3 display modes, badge, IMU, timer, sleep and voice transitions\n");
}
