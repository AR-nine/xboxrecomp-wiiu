#include "xr_default_main.h"
#include "extra_contract.h"
static bool register_functions(const XrXbeImage *image,XrIcallTable *table){
    return image->entry==0x11000&&xr_icall_add(table,0x11000,xr_extra_entry,NULL);
}
const XrDefaultProgram xr_default_program={
    .app_relative="wiiu/apps/xr-default-smoke",
    .xbe_path="D:\\default.xbe",
    .function_capacity=1,.viewport_width=640,.viewport_height=480,
    .register_functions=register_functions
};
