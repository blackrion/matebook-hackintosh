// SPDX-License-Identifier: MIT
#include "render_scene.h"

#include "oled_fixture.h"

int main(int argc,char **argv) {
    if (argc!=2) return 1;
    scene test={.draws=1,.background=background,.verify=verify,
                .input=create_target(true),.overlay=create_target(true)};
    int status=!fill(test.input,false) || !fill(test.overlay,true) ||
        run_render_scene(argv[1],true,false,&test,OLED_LAYERS);
    if (test.input) CFRelease(test.input);
    if (test.overlay) CFRelease(test.overlay);
    return status;
}
