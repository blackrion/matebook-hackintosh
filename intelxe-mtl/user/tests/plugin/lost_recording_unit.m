// Host only. Build with the plugin's clang flags, omitting -bundle. No ICD or GPU.
#include <assert.h>
#import "../../../nullmoth/plugin/NVMTLDevice.m"

static int offsets, binds;
static void VKAPI_CALL capture_offsets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout,
                                       uint32_t first, uint32_t count, const uint32_t *idx, const VkDeviceSize *off)
{
    assert(cb && bp == VK_PIPELINE_BIND_POINT_GRAPHICS && layout && !first && count == 3 && idx[2] == 1 && !off[2]);
    offsets++;
}
static void VKAPI_CALL capture_bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline pipeline)
{
    binds++;
}
static void mock_init(void) { g_state = 1; }

int main(void)
{
    static nvk_cmdbuf c;
    static nvk_pipeline p;
    static nvmtl_dbstate state;
    static nvmtl_dbpage page;
    static nvmtl_dbplan plan;
    static uint8_t bytes[4096];
    pthread_once(&g_vk_once, mock_init);
    page.m.map = bytes; page.m.size = sizeof bytes;
    state.pages = &page; state.gen = state.bound_gen = 1;
    p.layout = &p; p.dbplan[0] = p.dbplan[1] = &plan;
    pvkCmdSetDescriptorBufferOffsetsEXT = capture_offsets;
    g_heap_ready = g_dbuf = 1;
    c.cb = &c; c.db = &state;
    nvmtl_vk_cmd_bind_set(&c, &p);
    assert(offsets == 1 && !c.nobind);

    g_state = -1;
    nvmtl_vk_note_loss("fence", VK_ERROR_DEVICE_LOST, 1);
    state.lay[0] = VK_NULL_HANDLE;
    nvmtl_vk_cmd_bind_set(&c, &p); // recording already in progress at loss
    assert(c.nobind && offsets == 1);
    assert(!nvmtl_vk_cmd_begin(NULL, &c) && c.dead && c.cb);
    c.db = &state; // cached page, so allocation failure cannot hide a bad dispatch
    state.lay[0] = VK_NULL_HANDLE;
    pvkCmdBindPipeline = capture_bind;
    g_descriptor_state = -1; // classic allocation would be counted as OOM
    const uint32_t one[3] = {1, 1, 1};
    for (int model = 1; model >= 0; --model) {
        g_dbuf = model;
        c.nobind = 0;
        nvmtl_vk_cmd_bind_set(&c, &p);
        assert(c.nobind && offsets == 1);
        nvmtl_vk_cmd_dispatch(&c, &p, 1, 1, 1);
        nvmtl_vk_cmd_dispatch_threads(&c, &p, one, one);
        nvmtl_vk_cmd_dispatch_indirect_tg(&c, &p, NULL, 0, one);
        nvmtl_vk_cmd_dispatch_indirect(&c, &p, NULL, 0);
        assert(!nvmtl_vk_cmd_icb_dgc_dispatch(&c, &p, NULL, NULL, 0, one, NULL));
        assert(!nvmtl_vk_cmd_begin_pass(&c, NULL, &p));
        assert(!nvmtl_vk_cmd_empty_pass(&c, NULL));
        assert(!binds && !c.skipped && !c.skip_oom && !c.nsets);
    }
    nvmtl_inflight flight;
    assert(nvmtl_vk_submit_begin_at(&c, &flight, "lost test") == -3 && !flight.fence);
    // -3 is shared with a real submission that lost its queue. Only the
    // post-loss token is known to have never reached the GPU.
    __weak NVMTLSubmissionPart *deadPart, *uncertainPart;
    @autoreleasepool {
        NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
        deadPart = part;
        part->commands = c;
        nvmtl_quarantine_part(part, -3);
        part = [NVMTLSubmissionPart new];
        uncertainPart = part;
        nvmtl_quarantine_part(part, -3);
    }
    assert(!deadPart && uncertainPart);
    puts("lost recording: PASS");
    return 0;
}
