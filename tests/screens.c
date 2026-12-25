// Actual RGB565 frame renderer. On the host only, fix time, sensor and touches.
#include "muse_pixel.c"
#include <zlib.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <assert.h>
#include "mock_panel.h"
static void u32(uint32_t i) { i=htonl(i); fwrite(&i,1,4,stdout); }
static void section(const char type[4],const uint8_t *p,int n){
    u32(n);fwrite(type,1,4,stdout);
    uLong c=crc32(0,(const unsigned char*)type,4);
    if(n){ fwrite(p,1,n,stdout); c=crc32(c,p,n); }
    u32(c);
}
enum { S=466, PW=S*3, PITCH=1+PW*4 };
static uint16_t frame[S*S],partial[S*S];
static uint8_t data[S*PITCH],out[sizeof(data)+8192];
static void snapshot(int k,int width) {
    memset(frame,0,sizeof(frame));
    if(ks.page==KS_FACE) {
        muse_pixel_set_size(320);
        muse_pose_t pose={.mode=MUSE_MODE_IDLE,.t=2.3f,.mode_t=3.7f};
        muse_pixel_render(&pose);
        muse_pixel_scale(frame+73*S+73,S,0,319,0,319);
    } else {
        sakura_draw(frame,S,0,465,0,465);
        for(int j=0;j<466;j+=16)for(int i=0;i<466;i+=117)
             sakura_draw(partial+j*S+i,S,i,ks_min(i+116,465),j,ks_min(j+15,465));
        assert(!memcmp(frame,partial,sizeof(frame)));
    }
    for(int y=0;y<S;y++)for(int x=0;x<S;x++) {
        int m=y*(width*4+1)+1+4*(k*S+x);
        unsigned q=frame[y*S+x];
        data[m]=(q>>11)*255/31;data[m+1]=((q>>5)&63)*255/63;data[m+2]=(q&31)*255/31;
        data[m+3]=((2*x-465)*(2*x-465)+(2*y-465)*(2*y-465)<=466*466)?255:0;
    }
}
static void png(int width){
    fwrite("\211PNG\r\n\032\n",1,8,stdout);
    const uint8_t ihdr[]={0,0,width>>8,width&255,0,0,S>>8,S&255,8,6,0,0,0};
    section("IHDR",ihdr,13);
    uLongf n=sizeof(out);
    assert(compress2(out,&n,data,(width*4+1)*S,9)==Z_OK);
    section("IDAT",out,n);section("IEND",NULL,0);
}
int main(int argc,char**argv) {
    int mode=argc>1?atoi(argv[1]):0;
    ks.hour=argc>2?atoi(argv[2]):0;ks.minute=argc>3?atoi(argv[3]):19;
    ks.shift=1;ks.anim=5;ks.slot=1;
    if(mode==0) {
        for(int i=0;i<3;i++) {
            ks.style=i;ks.page=i==2?KS_FACE:KS_CLOCK;
            snapshot(i,PW);
        }
    } else if(mode==1) {
        ks.page=KS_CARD;
        snapshot(0,PW);ks.slot=2;snapshot(1,PW);
        ks.page=KS_IMU;sakura_update(true,12000,1798128000);
        snapshot(2,PW);
    } else if(mode==2) {
        ks.page=KS_MENU;snapshot(0,PW);
        ks.page=KS_TIMER;ks.display=72630;ks.running=true;ks.laps=1;ks.lap=25420;
        snapshot(1,PW);ks.page=KS_CLOCK;snapshot(2,PW);
    } else if(mode==4) {
        ks.page=KS_WOW;ks.prior=KS_FACE;
        ks.surprise=6;snapshot(0,PW);
        ks.surprise=14;snapshot(1,PW);
        ks.surprise=31;snapshot(2,PW);
    } else {
        ks.page=KS_CLOCK;
        snapshot(0,S);png(S);return 0;
    }
    png(PW);
}
