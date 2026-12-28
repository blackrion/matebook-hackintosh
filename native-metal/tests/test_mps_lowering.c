// SPDX-License-Identifier: MIT
#include "../compiler/air_to_intel.h"
#include "image_audit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int check(const char *path) {
    FILE *f=fopen(path,"rb");
    if (!f) return 1;
    unsigned char bytes[65536];
    size_t n=fread(bytes,1,sizeof(bytes),f);
    fclose(f);
    if (!n || n==sizeof(bytes)) return 1;
    char error[768]={0};
    nm_air_module_t m={0};
    nm_intel_cs_binary_t first={0},second={0};
    int status=1;
    if (!nm_air_bc_decode(bytes,n,"probe",&m,error,sizeof(error))) goto done;
    if ((strstr(path,"/fixed-textures.") || strstr(path,"/ref-textures.")) &&
        (m.arg_count!=2 || m.args[0].kind!=NM_ARG_TEXTURE || !m.args[0].array_ref ||
         m.args[0].sampled!=(strstr(path,"/fixed-textures.")!=NULL))) goto done;
    m.strided_callbacks=true;
    if (strstr(path,"/unbounded.")) {
        if (nm_compile_air_to_intel_cs(&m,32,&first,error,sizeof(error)) ||
            first.binary || !strstr(error,"dynamic alloca requires a size bound")) goto done;
        printf("%s rejected unbounded dynamic alloca\n",path);
        status=0;
        goto done;
    }
    if (!nm_compile_air_to_intel_cs(&m,32,&first,error,sizeof(error)) ||
        !nm_compile_air_to_intel_cs(&m,32,&second,error,sizeof(error))) goto done;
    if (!first.validated || !second.validated || !first.binary || !second.binary ||
        first.binary_size<16 || first.binary_size%8 || first.prog_offset>=first.binary_size ||
        first.binary_size!=second.binary_size || first.simd_size!=second.simd_size ||
        ((strstr(path,"/mma-") || strstr(path,"/fragment8.") || strstr(path,"/cooperative.") ||
          strstr(path,"/tile-copy.") || strstr(path,"/packed.")) && first.simd_size!=32) ||
        ((strstr(path,"/private.") || strstr(path,"/spill-pressure.")) && (!first.scratch_bytes || first.scratch_bytes!=second.scratch_bytes)) ||
        memcmp(first.binary,second.binary,first.binary_size)) goto done;
    // A partial subgroup cannot supply the other half of a 16x16 tile.
    if (strstr(path,"/mma-")) {
        nm_intel_cs_binary_t partial={0};
        bool accepted=nm_compile_air_to_intel_cs(&m,16,&partial,error,sizeof(error));
        nm_intel_cs_binary_dispose(&partial);
        if (accepted || !strstr(error,"simdgroup_matrix_16x16x16")) goto done;
    }
    printf("%s validated SIMD%u ISA=%u bytes, identical twice\n",path,first.simd_size,first.binary_size);
    status=0;
done:
    if (status) fprintf(stderr,"%s failed: %s\n",path,error);
    nm_intel_cs_binary_dispose(&first);
    nm_intel_cs_binary_dispose(&second);
    nm_air_module_dispose(&m);
    return status;
}

int main(int argc,char **argv) {
    if (argc<2) return 1;
    for (int i=1;i<argc;i++) if (check(argv[i])) return 1;
    return !audit_passed(audit_loaded_images());
}
