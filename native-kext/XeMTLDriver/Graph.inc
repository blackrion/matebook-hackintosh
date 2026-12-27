// SPDX-License-Identifier: MIT
// Second state/ISA island in the same command BO. The first attachment
// becomes the sampler binding, with no copy or intermediate CPU wait.
#include "xe_submit/surface_layout.h"
enum { SecondBase = BASE + XeGraphOffset };
#define BASE SecondBase
#define TEX (XeGraphInput - XeGraphOffset)
#define RT (XeGraphOutput - XeGraphOffset)
#include "xe_submit/render_batch.h"
size_t xeComposite(uint8_t *mem, const nm_render_program *p) {
    memcpy(mem+VS_OFFSET,p->vs_code,p->vs.base.base.program_size);
    memcpy(mem+FS_OFFSET,p->fs_code,p->fs.base.program_size);
    size_t n=build_batch(mem,p,true,LOCAL,NULL,NULL);
    if (!n || n>VS_OFFSET) return 0;
    struct isl_device dev={0};
    isl_device_init(&dev,p->dev);
    if (!surface(&dev,mem+STATE,SOURCE,ISL_FORMAT_B8G8R8A8_UNORM,false,true,2,NULL)) return 0;
    return n;
}
