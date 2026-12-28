// SPDX-License-Identifier: MIT
#define NM_MSAA
#include "edge_glass.h"

#include "msaa_fixture.h"

int main(int argc, char **argv) {
    bool offline = argc == 3 && !strcmp(argv[1],"--offline");
    if (argc != 2 && !offline) return 1;
    uint8_t *image = calloc(1,BYTES), *resolve = calloc(1,BYTES);
    bool ok = image && resolve;
    for (unsigned i=0; ok && i<2; i++) {
        nm_air_module_t vs={0}, fs={0};
        ok = decode_stage(argv[argc-1],i ? "resolve_vs" : "edge_vs",&vs,NULL) &&
             decode_stage(argv[argc-1],i ? "resolve_fs" : "edge_fs",&fs,NULL) &&
             (i ? fs.arg_count == 2 && fs.args[0].kind == NM_ARG_POSITION &&
              fs.args[1].kind == NM_ARG_TEXTURE && !fs.args[1].buffer_index : !fs.arg_count) &&
             prepare(i ? resolve : image,i ? RESOLVE : EDGE,&vs,&fs);
        nm_air_module_dispose(&vs);
        nm_air_module_dispose(&fs);
    }
    if (ok && !offline) {
        for (unsigned i=Z_OFFSET; i<RT; i+=4) *(uint32_t *)(image+i) = 0xff000000u;
        scene test = {.background=background,.verify=verify_msaa,.draws=1,.resolve_commands=resolve};
        ok = !submit(image,true,false,&test,false);
    }
    free(image);
    free(resolve);
    return !ok || !audit_passed(audit_loaded_images());
}
