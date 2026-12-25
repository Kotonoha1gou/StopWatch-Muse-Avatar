// SPDX-License-Identifier: Apache-2.0
// StopWatch 466x466. Renders only the requested rows into Muse's LVGL strips.
// All face state belongs to the LVGL task; no persistent full-screen buffer.
#include <stdint.h>
#include "neon_fields.h"
#include "badge_data.h"

extern void sakura_timer_capture(bool active);
extern bool sakura_next_button(int *kind,int64_t *ms);
extern bool sakura_shake(bool active);
extern bool sakura_accel(bool active,int *x,int *y,int *z);
extern const uint8_t *sakura_badge(int slot);
extern uint32_t sakura_badge_version(void);
void sakura_draw(uint16_t *dst,int stride,int x0,int x1,int y0,int y1);
void sakura_hit(int x,int y,bool held,int64_t ms);
int sakura_update(bool idle,int64_t ms,time_t utc);
enum { KS_FACE, KS_CLOCK, KS_MENU, KS_CARD, KS_IMU, KS_TIMER, KS_WOW };
typedef struct {
    int page, style, slot, hour, minute, ax,ay,az, anim, shift, laps;
    bool valid, running, dirty, armed;
    int prior, surprise;
    int64_t wow_start, calm_until, pet_until;
    int64_t idle_until,accumulated,since,last,lap,display,tick;
    uint32_t badge_rev;
} SakuraPanel;
static SakuraPanel ks = { .style=1, .hour=-1, .minute=-1 };
static int64_t ks_elapsed(int64_t ms) {
    return ks.accumulated+(ks.running ? ms-ks.since : 0);
}
// A physical key carries its sample time, not the time of the next paint.
// In particular a long hold that began with a lap must never erase a result.
static void ks_key(int kind,int64_t ms) {
    if (ks.page!=KS_TIMER || ms<ks.last) return;
    ks.last=ms;
    if (kind==1) {
        if(ks.running) ks.accumulated=ks_elapsed(ms);
        else ks.since=ms;
        ks.running=!ks.running;
        ks.armed=false;
    } else if (kind==2) {
        ks.armed=!ks.running;
        if(ks.running) {
            ks.lap=ks_elapsed(ms);
            if(ks.laps<2147483647)ks.laps++;
        }
    } else if ((kind==4 || (kind==3 && ks.armed)) && !ks.running) {
        ks.accumulated=0;ks.lap=0;ks.laps=0;ks.armed=false;
    }
    ks.display=ks_elapsed(ms);
    ks.dirty=true;
}
static void ks_buttons(void) {
    int code;
    int64_t event_ms;
    while (ks.page==KS_TIMER && sakura_next_button(&code,&event_ms))
        ks_key(code,event_ms);
}
static int ks_pet_frame(int64_t remaining) {
    if (remaining<=0 || remaining>1600) return -1;
    int t=1600-(int)remaining;
    if (t<880) return SAK_FR_SPIN_F0 + t/110;
    return SAK_FR_HAPPY_F0 + (t-880)/240;
}
static void ks_pet_end(void) {
    ks.pet_until=0;s_touch_frame=-1;
}
static void ks_tap(int x,int y,bool held,int64_t ms) {
    ks_pet_end();
    if(ks.page==KS_WOW) ks.page=ks.prior;
    ks.armed=false;
    ks.dirty=true;
    if(!held && (ks.page==KS_FACE ||
        (ks.page==KS_CLOCK && ks.style==1 && x>=176 && x<=290 && y>=343 && y<=447))) {
        ks.pet_until=ms+1600;
        if (ks.page==KS_FACE)ks.idle_until=ms+10000;
        return;
    }
    if (ks.page==KS_FACE) {ks.page=KS_MENU;return;}
    if (held) {ks.page=KS_FACE;ks.idle_until=ms+15000;return;}
    if (ks.page==KS_MENU) {
        if (y>=365) { ks.page=KS_FACE;ks.idle_until=ms+15000; }
        else if (x>=95 && x<371 && y>=82 && y<262) {
            ks.style=(y-82)/60;
            ks.page=ks.style==2?KS_FACE:KS_CLOCK;
        } else if(y>=275 && y<=349) {
            ks.page=x<172?KS_CARD:x<294?KS_IMU:KS_TIMER;
            if (ks.page==KS_CARD) ks.slot=1;
        }
    } else if (ks.page==KS_CARD) {
        if (y>402) ks.page=KS_MENU;
        else if (++ks.slot>3 || (ks.slot==3 && !sakura_badge(3))) ks.slot=1;
    } else if (ks.page==KS_TIMER && y>=265 && y<=366) {
        ks_key(x>=233 ? 1 : ks.running?2:4,ms);
    } else ks.page=KS_MENU;
}
void sakura_hit(int x,int y,bool held,int64_t ms) {
    ks_buttons();
    ks_tap(x,y,held,ms);
    sakura_timer_capture(ks.page==KS_TIMER);
}
void sakura_dark(void);
void sakura_dark(void) {
    // A sleeping display must not discard an active measurement or start
    // a voice recording instead of accepting the next stopwatch press.
    int x,y,z;
    ks_pet_end();
    sakura_shake(false);
    sakura_accel(false,&x,&y,&z);
    if (ks.page!=KS_TIMER) { ks.page=KS_FACE;ks.idle_until=0; }
    ks.dirty=true;
    sakura_timer_capture(ks.page==KS_TIMER);
}
static int ks_clamp(int x,int m) {return x < -m ? -m : x>m ? m : x;}
// Return 0 hidden, 1 visible unchanged, 2 redraw, 3 redraw pet only.
int sakura_update(bool idle,int64_t ms,time_t utc) {
    ks_buttons();
    if (!idle) {ks_pet_end();ks.page=KS_FACE;ks.idle_until=ms+10000;ks.armed=false;}
    sakura_timer_capture(ks.page==KS_TIMER);
    if (ks.page==KS_WOW) {
        if (ms-ks.wow_start>=1840) {
            ks.page=ks.prior;ks.dirty=true;
        } else {
            int phase=(int)((ms-ks.wow_start)/40);
            if(ks.surprise!=phase){ks.surprise=phase;ks.dirty=true;}
        }
    }
    if (ks.page==KS_FACE && idle) {
        if(!ks.idle_until)ks.idle_until=ms+10000;
        if(ks.style!=2 && ms>=ks.idle_until){ks.page=KS_CLOCK;ks.dirty=true;}
    }
    int next=ks_pet_frame(ks.pet_until-ms);
    bool pet_changed=(next!=s_touch_frame);
    s_touch_frame=next;
    bool watch=idle && next<0 && ks.style!=0 && ms>=ks.calm_until &&
         (ks.page==KS_FACE || ks.page==KS_CLOCK);
    if (sakura_shake(watch) && watch) {
        ks.prior=ks.page;
        ks.page=KS_WOW;ks.wow_start=ms;ks.surprise=0;
        ks.calm_until=ms+3000;ks.dirty=true;
    }
    int ax=0,ay=0,az=0;
    bool valid=sakura_accel(ks.page==KS_IMU,&ax,&ay,&az);
    if (!ks.page) return 0;
    int rc=ks.dirty ? 2:1;
    ks.dirty=false;
    if (ks.page==KS_CLOCK) {
        int h=-1,m=-1;
        if(utc>=1735689600 && utc<4102444800LL) {
            int local=(int)((utc+9*3600)%86400);
            h=local/3600;m=local/60%60;
        }
        int shift=(int)(ms/30000%6);
        if(h!=ks.hour || m!=ks.minute || shift!=ks.shift) {
            ks.hour=h;ks.minute=m;ks.shift=shift;rc=2;
        }
        if(pet_changed && rc==1)rc=3;
        int anim=(int)(ms/160%120);
        if(ks.style==1 && ks.anim!=anim) {ks.anim=anim;if(rc==1)rc=3;}
    } else if(ks.page==KS_CARD) {
        uint32_t rev=sakura_badge_version();
        if(ks.badge_rev!=rev){ks.badge_rev=rev;rc=2;}
        if(ks.slot==3 && !sakura_badge(3)){ks.slot=1;rc=2;}
    } else if (ks.page==KS_IMU && (ms>=ks.tick || rc==2)) {
        if(valid) {
            ks.ax=(ks.valid?ks.ax*2+ax:3*ax)/3;ks.ay=(ks.valid?ks.ay*2+ay:3*ay)/3;
            ks.az=(ks.valid?ks.az*2+az:3*az)/3;
        }
        ks.valid=valid; ks.tick=ms+100; rc=2;
    } else if (ks.page==KS_TIMER) {
        int64_t spent=ks_elapsed(ms<ks.last ? ks.last : ms);
        if(!ks.running || spent/100!=ks.display/100) {
            if(ks.display!=spent) rc=2;
            ks.display=spent;
        }
    }
    return rc;
}
typedef struct { uint16_t *p; int stride,x0,x1,y0,y1; } KSArea;
static inline int ks_max(int x,int y){return x>y?x:y;}
static inline int ks_min(int x,int y){return x<y?x:y;}
static inline void ks_box(KSArea *b,int x,int y,int w,int h,uint16_t c) {
    int l=ks_max(x,b->x0),r=ks_min(x+w-1,b->x1);
    if(l>r)return;
    for(int j=ks_max(y,b->y0);j<=ks_min(y+h-1,b->y1);++j) {
        uint16_t *row=b->p+(j-b->y0)*b->stride+(l-b->x0);
        for(int i=l;i<=r;i++)*row++=c;
    }
}
static void ks_disk(KSArea*b,int x,int y,int radius,int width,uint16_t c) {
    for(int j=ks_max(b->y0,y-radius);j<=ks_min(b->y1,y+radius);++j) {
        int d=(j-y)*(j-y);
        int outer=(int)sqrtf((float)(radius*radius-d)), inside=radius-width;
        int inner=(width>=radius || inside*inside<=d)?0:(int)sqrtf((float)(inside*inside-d));
        ks_box(b,x-outer,j,outer-inner+1,1,c);ks_box(b,x+inner,j,outer-inner+1,1,c);
    }
}
static void ks_glow(KSArea *b,int x,int y,int num,int phase){
    int a=ks_max(b->x0-x,0),z=ks_min(b->x1-x,125);
    if (z<a) return;

    for(int j=ks_max(b->y0-y,0);j<=ks_min(b->y1-y,173);++j){
        uint16_t *out=b->p+(j+y-b->y0)*b->stride+(a+x-b->x0);
        const uint8_t *f=(const uint8_t *)&glow_field[num]+64*(j/2);
        int dy=j&1;
        int base=phase+j/3+prism[(j+phase*2)&255];
        for(int i=a;i<=z;i++,out++){
            const uint8_t *q=f+i/2;
            int d=q[0]+q[i&1]+q[64*dy]+q[64*dy+(i&1)];
            if(d>=1000)continue;
            // Smooth changes in hue across curved glass, with a second
            // reflection in the inner edge of the tubular stroke.
            int col=(base+i/2+prism[(i+j/2+phase*3)&255]+(d>>4))&127;
            uint16_t c=glow_lut[col][d>>3];
            if (*out && c) {
                uint16_t o=*out;
                c=(uint16_t)(ks_max(c&0xf800,o&0xf800) | ks_max(c&0x7e0,o&0x7e0) | ks_max(c&31,o&31));
            }
            if(c)*out=c;
        }
    }
}
static void ks_star(KSArea*b,int x,int y,int n,uint16_t c) {
    ks_box(b,x-n,y,2*n+1,1,c);ks_box(b,x,y-n,1,2*n+1,c);
    if(n>=4)ks_box(b,x-1,y-1,3,3,0xffff);
}
static void ks_pet(KSArea*b,int x,int y,int size,int anim) {
    int idx=anim%24;
    int pose=idx==19?SAK_FR_BLINK_CLOSED:idx==18||idx==20?SAK_FR_BLINK_HALF:SAK_FR_IDLE_F0+(anim/3)%3;
    if(s_touch_frame>=0)pose=s_touch_frame;
    const sakura_frame_t *art=&SAKURA_FRAMES[pose];
    for(int j=ks_max(b->y0-y,0);j<=ks_min(b->y1-y,size-1);j++){
        for(int i=ks_max(b->x0-x,0);i<=ks_min(b->x1-x,size-1);i++) {
            int q=art->pixels[(j*64/size)*64+i*64/size];
            if(q)b->p[(j+y-b->y0)*b->stride+(i+x-b->x0)]=art->palette[q-1];
        }
    }
}
static void ks_time(KSArea *b) {
    const int dig[]={ks.hour/10,ks.hour%10,ks.minute/10,ks.minute%10};
    const int phases[]={-12,88,42,5};
    int sx=(ks.shift%3-1)*2,sy=(ks.shift/3)*3-1;
    for(int i=0;i<4;i++)ks_glow(b,111+118*(i%2)+sx,(ks.style==0?64:33)+154*(i/2)+sy,
        ks.hour<0?10:dig[i],phases[i]+ks.shift*6);
    if(ks.style==1){
    int bob=prism[(ks.anim*16)&255]/10;
    ks_pet(b,187+sx,345+bob,92,ks.anim);
    for(int s=-1;s<=1;s+=2){
        ks_star(b,233+s*66,392+s*bob,4+s*bob,0xfddf);
        ks_star(b,233+s*91,381-s*bob,2,0x867f);
        ks_star(b,233+s*112,400+s*bob,1,0x8937);
    }
    }
    ks_star(b,73+sx,183,4,0xfe75);ks_star(b,85+sx,157,1,0x83ff);
    ks_star(b,390+sx,248,4,0x969f);ks_star(b,403+sx,230,1,0xfd1d);
    ks_star(b,66+sx,293,2,0xedfd);ks_star(b,377+sx,125,2,0x97ff);
}
// Five-column UI type. Each byte is a column, bit zero at the top.
static const uint8_t ks_letters[][5]={
 {62,81,73,69,62},{0,66,127,64,0},{98,81,73,73,70},{34,65,73,73,54},{24,20,18,127,16},
 {39,69,69,69,57},{62,73,73,73,50},{1,113,9,5,3},{54,73,73,73,54},{38,73,73,73,62},
 {126,9,9,9,126},{127,73,73,73,54},{62,65,65,65,34},{127,65,65,34,28},{127,73,73,73,65},
 {127,9,9,9,1},{62,65,73,73,122},{127,8,8,8,127},{0,65,127,65,0},{32,64,65,63,1},
 {127,8,20,34,65},{127,64,64,64,64},{127,2,12,2,127},{127,4,8,16,127},{62,65,65,65,62},
 {127,9,9,9,6},{62,65,81,33,94},{127,9,25,41,70},{38,73,73,73,50},{1,1,127,1,1},
 {63,64,64,64,63},{31,32,64,32,31},{63,64,56,64,63},{99,20,8,20,99},{3,4,120,4,3},{97,81,73,69,67},
 {0,0,36,0,0},{0,96,96,0,0},{8,8,62,8,8},{8,8,8,8,8},{0,0,0,0,0}
};
static void ks_label(KSArea*b,int mid,int top,const char *text,int scale,uint16_t c){
    if(top>b->y1 || top+7*scale<=b->y0)return;
    int x=mid-((int)strlen(text)*6-1)*scale/2;
    for(;*text;text++,x+=6*scale) {
        unsigned ch=(unsigned char)*text;
        int id=ch>='A' && ch<='Z' ? 10+ch-'A':ch>='0'&&ch<='9'?ch-'0':
               ch==':'?36:ch=='.'?37:ch=='+'?38:ch=='-'?39:40;
        for(int i=0;i<5;i++)for(int j=0;j<7;j++)
            if(ks_letters[id][i]&(1<<j))ks_box(b,x+i*scale,top+j*scale,scale,scale,c);
    }
}
static void ks_pill(KSArea*b,int x,int y,int w,int h,uint16_t c){
    int r=h/2;
    ks_box(b,x-w/2+r,y-r,w-2*r+1,h+1,c);
    ks_disk(b,x-w/2+r,y,r,r,c); ks_disk(b,x+w/2-r,y,r,r,c);
}
static void ks_menu(KSArea*b){
    ks_label(b,233,52,"DISPLAY",3,0xfdbd);
    const char *styles[]={"CLOCK","CLOCK + PET","PET"};
    for(int i=0;i<3;i++){
        int y=112+60*i;
        ks_pill(b,233,y,256,48,i==ks.style?0xfe19:0x2108);
        ks_label(b,233,y-10,styles[i],3,i==ks.style?0x1066:0xf7bf);
    }
    const char *names[]={"BADGE","IMU","TIMER"};
    for(int i=0;i<3;i++){
        int x=111+122*i;
        ks_pill(b,x,313,110,58,0x1189);
        ks_label(b,x,303,names[i],3,0x97df);
    }
    ks_label(b,233,385,"BACK",3,0xdedf);
}
static void ks_card(KSArea*b){
    const uint8_t *p=sakura_badge(ks.slot);
    int width=p?240:ks.slot==1?346:315;
    int origin=(466-width)/2;
    for(int j=ks_max(b->y0-origin,0);j<=ks_min(b->y1-origin,width-1);j++){
        for(int i=ks_max(b->x0-origin,0);i<=ks_min(b->x1-origin,width-1);i++){
            uint16_t color;
            if(p){
                unsigned index=p[512+j*240+i]*2;
                color=(uint16_t)(p[index]|p[index+1]<<8);
            }else if(ks.slot==1){
                if((i-173)*(i-173)+(j-173)*(j-173)>173*173)continue;
                color=bird_rgb[(j*256/346)*256+i*256/346];
            }else color=link_modules[(j/7)*45+i/7]?0:0xffff;
            b->p[(j+origin-b->y0)*b->stride+(i+origin-b->x0)]=color;
        }
    }
    if(ks.slot==1&&!p)ks_disk(b,233,233,176,3,0xfe17);
    ks_label(b,233,29,p?"BADGE":ks.slot==1?"HELLO":"LINK",3,0xff9e);
    int count=sakura_badge(3)?3:2;
    for(int i=0;i<count;i++)ks_disk(b,233-(count-1)*12+i*24,425,i+1==ks.slot?6:4,6,i+1==ks.slot?0xfdbb:0x5b30);
}
static void ks_imu(KSArea*b){
    ks_label(b,233,40,"IMU",4,0xc75f);
    ks_disk(b,233,199,116,2,0x4bf2);ks_disk(b,233,199,76,1,0x31ea);
    ks_box(b,117,199,233,1,0x31ea);ks_box(b,233,83,1,233,0x31ea);
    ks_disk(b,233,199,24,2,0x7cd5);
    if(!ks.valid){ks_label(b,233,350,"WAITING",3,0xfe39);return;}
    int x=233+ks_clamp(ks.ax,1000)*91/1000, y=199-ks_clamp(ks.ay,1000)*91/1000;
    ks_disk(b,x,y,21,21,0x7893);ks_disk(b,x,y,16,16,0xface);ks_disk(b,x-3,y-4,10,10,0xfe38);
    ks_disk(b,x-6,y-7,5,5,0xffff);
    char label[16];int values[]={ks.ax,ks.ay,ks.az};
    for(int i=0;i<3;i++){
        int cx=125+108*i;
        snprintf(label,sizeof(label),"%c",'X'+i);ks_label(b,cx,333,label,3,0x97df);
        snprintf(label,sizeof(label),"%+d",values[i]);ks_label(b,cx,364,label,3,0xf7df);
    }
    ks_label(b,233,402,"MG",2,0x9cd3);
}
static void ks_timer(KSArea*b){
    ks_label(b,233,70,"STOPWATCH",3,0x9fdf);
    char label[36];
    int t=(int)((ks.display/10)%36000000);
    snprintf(label,sizeof(label),"%02d:%02d:%02d",t/360000,t/6000%60,t/100%60);
    ks_label(b,233,126,label,7,0xffff);
    snprintf(label,sizeof(label),".%02d",t%100);
    ks_label(b,233,192,label,6,0xfe1b);
    if(ks.laps){
        int v=(int)((ks.lap/10)%36000000);
        snprintf(label,sizeof(label),"LAP %d  %02d:%02d:%02d.%02d",ks.laps%1000,v/360000,v/6000%60,v/100%60,v%100);
        ks_label(b,233,248,label,2,0x9eff);
    }
    // With USB at the bottom, yellow is on the left and blue on the right.
    ks_pill(b,148,315,150,68,0xfe47);
    ks_label(b,148,302,ks.running?"LAP":"RESET",4,0x20a2);
    ks_pill(b,318,315,150,68,0x45ff);
    ks_label(b,318,302,ks.running?"STOP":"START",4,0x0825);
    if (!ks.running && ks.display)
        ks_label(b,233,358,"HOLD YELLOW 1S",2,0xfe47);
    ks_label(b,233,391,"BACK",3,0xc65e);
}
// Shake: crouch, two startled hops, blink, recover. No spin or hearts.
static void ks_wow(KSArea *b) {
    int n=ks.surprise;
    const int8_t dy[]={4,13,20,1,-19,-34,-43,-46,-46,-43,-38,-30,-18,-6,6,10,0,-9,-14,-17,-16,-12,-6,0,5,2,0};
    int jump=n<27?dy[n]:0;
    int pose=n<3?SAK_FR_BLINK_CLOSED:n<14?SAK_FR_SPEAK_A_F0:
             n<24?SAK_FR_SPEAK_I_F0:n<27?SAK_FR_BLINK_CLOSED:SAK_FR_IDLE_F0;
    int side=320, mid=251+jump;
    if (ks.prior==KS_CLOCK) {
        int extent=n<5?n+1:n>40?46-n:6;
        side=92+38*extent;
        mid+=(6-extent)*25;
    }
    int cx=233+((n>=6 && n<20)?(n%4<2?-4:4):0);
    int x=cx-side/2,y=mid-side/2;
    const sakura_frame_t *src=&SAKURA_FRAMES[pose];
    for (int j=ks_max(b->y0-y,0);j<=ks_min(b->y1-y,side-1);j++) {
        int v=j*64/side;
        for (int i=ks_max(b->x0-x,0);i<=ks_min(b->x1-x,side-1);i++) {
            int u=i*64/side;
            int q=src->pixels[v*64+u];
            if(q) b->p[(j+y-b->y0)*b->stride+(i+x-b->x0)]=src->palette[q-1];
        }
    }
    // Twin punctuation, alternating sparks and short trails round the feet.
    if(n>=3 && n<24) {
        for(int k=0;k<2;k++){
            int px=243+k*24,py=35+k*4+jump/3;
            uint16_t c=k?0xfeb2:0xff87;
            ks_box(b,px-6,py-9,15,21,c);
            ks_box(b,px-3,py+12,9,11,c);
            ks_box(b,px-4,py+30,11,10,c);
            ks_box(b,px-3,py-6,4,11,0xfffd);
        }
        if(jump<0)for(int i=-1;i<=1;i++)
            ks_box(b,231+i*39,389-7*(i!=0),4,6-jump/3,0xedfb);
    }
    for(int k=0;k<6;k++){
        int t=(n+k*5)%12;
        int px=(k%2?1:-1)*(k<2?127:k<4?174:132);
        ks_star(b,233+px,121+106*(k/2)+t,2+(t<6?t:11-t),k%3==1?0x9fff:k%3?0xfdbd:0xffb1);
    }
}

void sakura_draw(uint16_t*dst,int stride,int x0,int x1,int y0,int y1){
    KSArea b={dst,stride,x0,x1,y0,y1};
    ks_box(&b,0,0,466,466,0);
    switch(ks.page){
        case KS_CLOCK: ks_time(&b);break;
        case KS_MENU: ks_menu(&b);break;
        case KS_CARD: ks_card(&b);break;
        case KS_IMU: ks_imu(&b);break;
        case KS_TIMER: ks_timer(&b);break;
        case KS_WOW: ks_wow(&b);break;
        default:break;
    }
}
