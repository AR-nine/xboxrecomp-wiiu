#include "xr_nt.h"
#include "hal/display_state.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <stdio.h>
extern int external_cpp_check(void);
extern int external_guest_ref_check(void);
int main(void){
    WHBProcInit();HalDisplayState state=hal_display_init();
    int ok=external_cpp_check()&&hal_display_plan(&state).overlay;
    int refs=external_guest_ref_check();
    if(WHBMountSdCard()){
        char path[512];snprintf(path,sizeof path,"%s/xr-external-smoke.txt",WHBGetSdCardMountPath());
        FILE *f=fopen(path,"w");if(f){fprintf(f,"external_c_cpp=%d\nguest_ref=%d\n",ok,refs);fclose(f);}WHBUnmountSdCard();
    }WHBProcShutdown();return ok&&refs?0:1;
}
