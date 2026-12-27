/* Independent read-only import probe: never starts or executes guest code. */
#include "xr_xbe_loader.h"
#include "xr_kernel_data.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <stdio.h>
int main(void){
    WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    char input[1024],output[1024],keys[1024];const char *root=WHBGetSdCardMountPath();
    snprintf(input,sizeof input,"%s/xr-preflight-input.xbe",root);
    snprintf(keys,sizeof keys,"%s/xr-preflight-keys.bin",root);
    snprintf(output,sizeof output,"%s/xr-import-preflight.txt",root);
    FILE *log=fopen(output,"w");if(!log){WHBUnmountSdCard();WHBProcShutdown();return 2;}
    fprintf(log,"sd=1 mode=import_preflight_only\n");
    XrMemory mem={0};XrXbeImage image={0};XrXbeDiagnostic diag={0};int rc=1;
    if(xr_memory_init(&mem)){
        fprintf(log,"ram=64MiB\n");
        XrKeysStatus ks=xr_kernel_data_load_keys_file(&mem,keys);fprintf(log,"key_file_status=%u\n",(unsigned)ks);
        FILE *f=NULL;if(ks==XR_KEYS_OK||ks==XR_KEYS_ABSENT)f=fopen(input,"rb");
        if(f){XrXbeStatus st=xr_xbe_load(f,&mem,&image,&diag);fclose(f);
            fprintf(log,"xbe=%s detail=%08x\nimport_count=%u missing_unique=%u\n",xr_xbe_status_name(st),diag.detail,diag.import_count,diag.missing_count);
            for(unsigned o=0;o<=XR_XBE_MAX_IMPORT_ORDINAL;o++)if(xr_xbe_missing_import(&diag,o))fprintf(log,"missing_import=%u (0x%03x)\n",o,o);
            if(st==XR_XBE_OK){fprintf(log,"entry=%08x\n",image.entry);rc=0;xr_xbe_unload(&image);}
        }else fprintf(log,"input=not_checked\n");
        xr_memory_shutdown(&mem);
    }else fprintf(log,"ram=failed\n");
    fprintf(log,"guest_thread=not_started (diagnostic_only)\n");fclose(log);WHBUnmountSdCard();WHBProcShutdown();return rc;
}
