// SPDX-License-Identifier: MIT
#include "../../matebook14-native/tools/native-bringup/gva-abi/avd_abi_25g342.h"
#include <dlfcn.h>
#include <string.h>

// No replay marker, real service handles, driver creation or queue submission.
int main(int argc, char **argv) {
    if (argc!=2) return 2;
    void *lib=dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    if (!lib) return 3;
    int32_t (*create)(avd_table **,const avd_input *,avd_info *)=dlsym(lib,"AVD_CreateAVDAccelerator");
    int32_t (*destroy)(avd_table *)=dlsym(lib,"AVD_DestroyAVDAccelerator");
    uint32_t services[32]={0};
    avd_input input={.services=services,.mask=1};
    avd_info info={0};
    avd_table *table=NULL;
    if (!create || !destroy || create(&table,&input,&info) || !table) return 4;
    int ok=info.renderer==0x01080001 && info.capabilities &&
           !memcmp(info.name_prefix,"XeVADriver",sizeof("XeVADriver"));
    if (destroy(table)) return 5;
    dlclose(lib);
    return ok ? 0 : 6;
}
