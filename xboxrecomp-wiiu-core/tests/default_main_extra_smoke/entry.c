#include "recomp_types.h"
#include "extra_contract.h"
/* Independent synthetic native callback; no main or program descriptor. */
bool xr_extra_entry(XrGuestThread *thread,void *context){
    (void)context;
    uint64_t value=0;
    if(!xr_guest_load(thread->memory,thread->tls+4,4,&value)||value!=XR_EXTRA_COOKIE)return false;
    g_esp+=4;
    return true;
}
