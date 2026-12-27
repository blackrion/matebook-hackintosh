// SPDX-License-Identifier: MIT
// Each operation runs synchronously on one queue worker. No cross-queue
// timestamp storage, even when different queues share a submission lock.
static _Thread_local XeTimes *currentTimes;
void xeMeasure(XeTimes *times) { currentTimes=times; }

static bool queryClock(struct drm_xe_engine_class_instance engine,
                       struct drm_xe_query_engine_cycles *anchor, unsigned *hz) {
    struct { uint32_t count, pad; struct drm_xe_gt gt[2]; } list={0};
    struct drm_xe_device_query q={.query=DRM_XE_DEVICE_QUERY_GT_LIST};
    if (xe_ioctl(DRM_IOCTL_XE_DEVICE_QUERY,&q) || q.size>sizeof(list)) return false;
    q.data=(uintptr_t)&list;
    if (xe_ioctl(DRM_IOCTL_XE_DEVICE_QUERY,&q) || !list.count || !list.gt[0].reference_clock) return false;
    *hz=list.gt[0].reference_clock;
    anchor->eci=engine;
    q=(struct drm_xe_device_query){.query=DRM_XE_DEVICE_QUERY_ENGINE_CYCLES,
        .size=sizeof(*anchor),.data=(uintptr_t)anchor};
    return !xe_ioctl(DRM_IOCTL_XE_DEVICE_QUERY,&q) && anchor->width>=32;
}

static bool instrument(uint8_t *mem,size_t bytes,unsigned sync,bool compute) {
    const size_t stamp=4*GFX125_MI_STORE_REGISTER_MEM_length;
    size_t stall=compute ? 4*GFX125_PIPE_CONTROL_length : 0;
    if (bytes<4 || bytes+2*stamp+stall>VS_OFFSET || bytes%4) return false;
    uint32_t end;
    GFX125_MI_BATCH_BUFFER_END_pack(NULL,&end,&(struct GFX125_MI_BATCH_BUFFER_END){
        GFX125_MI_BATCH_BUFFER_END_header});
    if (memcmp(mem+bytes-4,&end,4)) return false;
    memmove(mem+stamp,mem,bytes-4);
    uint8_t *tail=mem+stamp+bytes-4;
    // Render and BLT already terminate in a stalling flush.
    if (compute)
        GFX125_PIPE_CONTROL_pack(NULL,tail,&(struct GFX125_PIPE_CONTROL){
            GFX125_PIPE_CONTROL_header,.CommandStreamerStallEnable=true});
    for (unsigned i=0;i<2;i++)
        GFX125_MI_STORE_REGISTER_MEM_pack(NULL,i ? tail+stall : mem,
            &(struct GFX125_MI_STORE_REGISTER_MEM){GFX125_MI_STORE_REGISTER_MEM_header,
            .AddCSMMIOStartOffset=1,.RegisterAddress=0x358,.MemoryAddress=BASE+sync+16+i*4});
    memcpy(tail+stall+stamp,&end,4);
    return true;
}
