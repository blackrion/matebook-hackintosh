// SPDX-License-Identifier: MIT
#include <CoreVideo/CVPixelBuffer.h>
#include "render_scene.h"
#include <math.h>

#include "yuv_fixture.h"

int main(int argc,char **argv) {
    if (argc!=3 || (strcmp(argv[1],"nv12") && strcmp(argv[1],"p010"))) return 1;
    ten=!strcmp(argv[1],"p010");
    IOSurfaceRef io=create_video();
    if (!io) return 1;
    const scene test={.draws=1,.background=background,.verify=verify,.input=io};
    int status=!populate(io) || run_render_scene(argv[2],true,false,&test,ten ? YUV10 : YUV8);
    CFRelease(io);
    return status;
}
