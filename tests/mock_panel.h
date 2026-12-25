#pragma once
static bool mock_accel_active;
bool sakura_accel(bool on,int*x,int*y,int*z){
    mock_accel_active=on;
    *x=292;*y=376;*z=879;
    return on;
}
const uint8_t *sakura_badge(int slot){(void)slot;return NULL;}
uint32_t sakura_badge_version(void){return 0;}
static bool mock_timer_active, mock_shake_active,mock_wow;
static int pending_button;
static int64_t pressed_ms;
void sakura_timer_capture(bool active){mock_timer_active=active;}
bool sakura_next_button(int *k,int64_t *ms){
    if(!pending_button)return false;
    *k=pending_button;pending_button=0;*ms=pressed_ms;return true;
}
bool sakura_shake(bool on){mock_shake_active=on;bool r=on&&mock_wow;mock_wow=false;return r;}
