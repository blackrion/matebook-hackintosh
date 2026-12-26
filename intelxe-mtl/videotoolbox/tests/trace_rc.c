// SPDX-License-Identifier: MIT
// Test-only pass-through for vtencq --lib, selected explicitly via INTELXE_ANV.
// Observe the actual FFmpeg -> ANV calls without changing their arguments.
// The harness uses a single Intel ICD and one active device at a time.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkGetDeviceProcAddr gdpa;
static PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR capabilities;
static PFN_vkCmdBeginVideoCodingKHR begin;
static PFN_vkCmdControlVideoCodingKHR control;
static PFN_vkCmdEncodeVideoKHR encode;
static PFN_vkCreateQueryPool create_pool;
static PFN_vkGetQueryPoolResults get_results;
static VkQueryPool feedback_pool;

static const void *find(const void *head, VkStructureType type) {
    for (const VkBaseInStructure *p = head; p; p = p->pNext)
        if (p->sType == type) return p;
    return NULL;
}

static VkResult trace_caps(VkPhysicalDevice device, const VkVideoProfileInfoKHR *profile,
                           VkVideoCapabilitiesKHR *caps) {
    VkResult result = capabilities(device, profile, caps);
    if (result != VK_SUCCESS) return result;
    const VkVideoEncodeCapabilitiesKHR *ec = find(caps->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR);
    if (!ec) return result;
    const VkVideoEncodeH265CapabilitiesKHR *hevc = find(ec->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR);
    const VkVideoEncodeH265ProfileInfoKHR *p = find(profile->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR);
    fprintf(stderr, "VKCAP op=%#x depth=%#x profile=%d flags=%#x modes=%#x layers=%u maxBitrate=%" PRIu64
            " levels=%u granularity=%ux%u feedback=%#x", profile->videoCodecOperation, profile->lumaBitDepth,
            p ? (int)p->stdProfileIdc : -1, ec->flags, ec->rateControlModes, ec->maxRateControlLayers, ec->maxBitrate,
            ec->maxQualityLevels, ec->encodeInputPictureGranularity.width, ec->encodeInputPictureGranularity.height,
            ec->supportedEncodeFeedbackFlags);
    if (hevc)
        fprintf(stderr, " hevcFlags=%#x stdFlags=%#x qp=%d..%d subLayers=%u requiresGopRemaining=%u refsP/B/L1=%u/%u/%u",
                hevc->flags, hevc->stdSyntaxFlags, hevc->minQp, hevc->maxQp, hevc->maxSubLayerCount,
                hevc->requiresGopRemainingFrames, hevc->maxPPictureL0ReferenceCount,
                hevc->maxBPictureL0ReferenceCount, hevc->maxL1ReferenceCount);
    fputc('\n', stderr);
    return result;
}

static void trace_rate(const char *cmd, VkFlags flags, const void *chain) {
    const VkVideoEncodeRateControlInfoKHR *rc = find(chain, VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR);
    const VkVideoEncodeQualityLevelInfoKHR *q = find(chain, VK_STRUCTURE_TYPE_VIDEO_ENCODE_QUALITY_LEVEL_INFO_KHR);
    fprintf(stderr, "VKRC %s flags=%#x quality=%d", cmd, flags, q ? (int)q->qualityLevel : -1);
    if (!rc) { fputs(" rc=absent\n", stderr); return; }
    fprintf(stderr, " mode=%#x layers=%u buffer_ms=%u initial_ms=%u", rc->rateControlMode,
            rc->layerCount, rc->virtualBufferSizeInMs, rc->initialVirtualBufferSizeInMs);
    const VkVideoEncodeH265RateControlInfoKHR *hevc = find(rc->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR);
    if (hevc)
        fprintf(stderr, " hevcFlags=%#x gop=%u idr=%u consecutiveB=%u subLayers=%u", hevc->flags,
                hevc->gopFrameCount, hevc->idrPeriod, hevc->consecutiveBFrameCount, hevc->subLayerCount);
    for (uint32_t i = 0; i < rc->layerCount; i++) {
        const VkVideoEncodeRateControlLayerInfoKHR *layer = &rc->pLayers[i];
        fprintf(stderr, " layer=%u avg=%" PRIu64 " max=%" PRIu64 " fps=%u/%u", i, layer->averageBitrate,
                layer->maxBitrate, layer->frameRateNumerator, layer->frameRateDenominator);
        const VkVideoEncodeH265RateControlLayerInfoKHR *h = find(layer->pNext,
            VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_LAYER_INFO_KHR);
        if (h)
            fprintf(stderr, " minQp=%u:%d/%d/%d maxQp=%u:%d/%d/%d limitFrame=%u", h->useMinQp,
                    h->minQp.qpI, h->minQp.qpP, h->minQp.qpB, h->useMaxQp, h->maxQp.qpI,
                    h->maxQp.qpP, h->maxQp.qpB, h->useMaxFrameSize);
    }
    fputc('\n', stderr);
}

static void trace_begin(VkCommandBuffer cmd, const VkVideoBeginCodingInfoKHR *info) {
    trace_rate("begin", info->flags, info->pNext);
    begin(cmd, info);
}
static void trace_control(VkCommandBuffer cmd, const VkVideoCodingControlInfoKHR *info) {
    trace_rate("control", info->flags, info->pNext);
    control(cmd, info);
}
static void trace_encode(VkCommandBuffer cmd, const VkVideoEncodeInfoKHR *info) {
    const VkVideoEncodeH265PictureInfoKHR *pic = find(info->pNext, VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PICTURE_INFO_KHR);
    if (pic && pic->naluSliceSegmentEntryCount) {
        const VkVideoEncodeH265NaluSliceSegmentInfoKHR *s = pic->pNaluSliceSegmentEntries;
        fprintf(stderr, "VKH265 poc=%d type=%d tid=%d slices=%u constantQp=%d sliceDelta=%d\n",
                pic->pStdPictureInfo->PicOrderCntVal, pic->pStdPictureInfo->pic_type, pic->pStdPictureInfo->TemporalId,
                pic->naluSliceSegmentEntryCount, s->constantQp, s->pStdSliceSegmentHeader->slice_qp_delta);
    }
    encode(cmd, info);
}

// FFmpeg 9.0.2 requests 32-bit offset, bytes written and completion status.
// Count bytes here, before Annex B conversion, SEI insertion or VT accounting.
static VkResult trace_create_pool(VkDevice device, const VkQueryPoolCreateInfo *info,
                                  const VkAllocationCallbacks *alloc, VkQueryPool *pool) {
    VkResult result = create_pool(device, info, alloc, pool);
    if (result == VK_SUCCESS && info->queryType == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR) {
        const VkQueryPoolVideoEncodeFeedbackCreateInfoKHR *feedback =
            find(info->pNext, VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR);
        if (feedback && feedback->encodeFeedbackFlags == (VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
                                                         VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR))
            feedback_pool = *pool;
    }
    return result;
}

static VkResult trace_results(VkDevice device, VkQueryPool pool, uint32_t first, uint32_t count,
                              size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags flags) {
    VkResult result = get_results(device, pool, first, count, size, data, stride, flags);
    if (result == VK_SUCCESS && pool == feedback_pool && count == 1 && size == 3 * sizeof(uint32_t) &&
        flags == VK_QUERY_RESULT_WITH_STATUS_BIT_KHR) {
        const uint32_t *v = data;
        fprintf(stderr, "VKBYTES offset=%u written=%u status=%d\n", v[0], v[1], (int32_t)v[2]);
    }
    return result;
}

static PFN_vkVoidFunction trace_device_proc(VkDevice device, const char *name) {
    PFN_vkVoidFunction fn = gdpa(device, name);
    if (!fn) return NULL;
    if (!strcmp(name, "vkCmdBeginVideoCodingKHR")) {
        begin = (PFN_vkCmdBeginVideoCodingKHR)fn;
        return (PFN_vkVoidFunction)trace_begin;
    }
    if (!strcmp(name, "vkCmdControlVideoCodingKHR")) {
        control = (PFN_vkCmdControlVideoCodingKHR)fn;
        return (PFN_vkVoidFunction)trace_control;
    }
    if (!strcmp(name, "vkCmdEncodeVideoKHR")) {
        encode = (PFN_vkCmdEncodeVideoKHR)fn;
        return (PFN_vkVoidFunction)trace_encode;
    }
    if (!strcmp(name, "vkCreateQueryPool")) {
        create_pool = (PFN_vkCreateQueryPool)fn;
        return (PFN_vkVoidFunction)trace_create_pool;
    }
    if (!strcmp(name, "vkGetQueryPoolResults")) {
        get_results = (PFN_vkGetQueryPoolResults)fn;
        return (PFN_vkVoidFunction)trace_results;
    }
    return fn;
}

static void load_anv(void) {
    void *h = dlopen("/Library/GPUBundles/nvmtl/libvulkan_intel.dylib", RTLD_NOW | RTLD_LOCAL);
    if (h) gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
    if (!gipa) fprintf(stderr, "ANV unavailable: %s\n", dlerror());
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, load_anv);
    PFN_vkVoidFunction fn = gipa ? gipa(instance, name) : NULL;
    if (!fn) return NULL;
    if (!strcmp(name, "vkGetDeviceProcAddr")) {
        gdpa = (PFN_vkGetDeviceProcAddr)fn;
        return (PFN_vkVoidFunction)trace_device_proc;
    }
    if (!strcmp(name, "vkGetPhysicalDeviceVideoCapabilitiesKHR")) {
        capabilities = (PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR)fn;
        return (PFN_vkVoidFunction)trace_caps;
    }
    return fn;
}
