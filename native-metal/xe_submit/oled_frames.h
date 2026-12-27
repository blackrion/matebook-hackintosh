// SPDX-License-Identifier: MIT
#pragma once

static int compare_ms(const void *a, const void *b) {
    double x=*(const double *)a, y=*(const double *)b;
    return (x>y)-(x<y);
}

static bool oled_frames(struct drm_xe_exec *ex, struct drm_xe_wait_user_fence *wait,
                        struct drm_xe_sync *uf, volatile uint64_t *sync, unsigned count) {
    struct drm_xe_device_query q={.query=DRM_XE_DEVICE_QUERY_GT_LIST};
    if (xe_ioctl(DRM_IOCTL_XE_DEVICE_QUERY,&q) || q.size<sizeof(struct drm_xe_query_gt_list)+sizeof(struct drm_xe_gt)
        || q.size>4096) return false;
    struct drm_xe_query_gt_list *list=calloc(1,q.size);
    if (!list) return false;
    q.data=(uintptr_t)list;
    unsigned hz=0;
    if (!xe_ioctl(DRM_IOCTL_XE_DEVICE_QUERY,&q) && list->num_gt &&
        list->gt_list[0].type==DRM_XE_QUERY_GT_TYPE_MAIN) hz=list->gt_list[0].reference_clock;
    free(list);
    if (!hz || !counters_unchanged()) return false;
    double gpu[60], host[60];
    unsigned late=0, shorter=0;
    uint64_t first=0, last=0;
    uint64_t begin=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (!count || count>60) return false;
    for (unsigned i=0;i<count;i++) {
        wait->value=++uf->timeline_value;
        wait->timeout=2000000000ll;
        sync[1]=sync[2]=sync[3]=0;
        cpu_clflush_range(sync,64);
        uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (xe_ioctl(DRM_IOCTL_XE_EXEC,ex) || xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE,wait)) {
            perror("OLED EXEC/fence");
            return false;
        }
        host[i]=(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start)/1e6;
        cpu_clflush_range(sync,64);
        if (sync[0]!=wait->value || sync[1]!=POST || !sync[2] || !sync[3]) {
            fprintf(stderr,"frame=%u fence=%llx wanted=%llx post=%llx stamps=%llu,%llu\n",
                    i+1,sync[0],(uint64_t)wait->value,sync[1],sync[2],sync[3]);
            return false;
        }
        // A sub-2s interval fits in the low dword, including across a wrap.
        gpu[i]=(uint32_t)(sync[3]-sync[2])*1000.0/hz;
        if (!i) first=sync[2];
        if (!gpu[i] || gpu[i]>2000 || (i && (int32_t)(sync[2]-last)<0)) {
            fprintf(stderr,"frame=%u GPU %.6f ms host %.6f ms stamps=%llu,%llu clock=%u\n",
                    i+1,gpu[i],host[i],sync[2],sync[3],hz);
            return false;
        }
        last=sync[3];
        shorter+=gpu[i]>host[i];
        late+=gpu[i]>1000.0/120;
    }
    // Report per-frame disagreement, then cross-check the clock rate over
    // the whole sequence including inter-submit gaps. Never trim outliers.
    double wall=(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-begin)/1e6;
    double span=(uint32_t)(last-first)*1000.0/hz;
    printf("GPU span=%.6f ms host span=%.6f ms shorter_host_samples=%u\n",span,wall,shorter);
    if (!counters_unchanged() || span<=0 || wall<=0) return false;
    for (unsigned i=0;i<count;i++)
        printf("frame=%u gpu_ms=%.6f exec_fence_ms=%.6f\n",i+1,gpu[i],host[i]);
    qsort(gpu,count,sizeof(double),compare_ms);
    printf("RCS0 clock=%u frames=%u GPU ms p50=%.6f p95=%.6f max=%.6f over_120Hz=%u\n",
           hz,count,gpu[(count-1)/2],gpu[(95*count-1)/100],gpu[count-1],late);
    return true;
}
