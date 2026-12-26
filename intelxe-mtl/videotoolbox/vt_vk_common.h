// SPDX-License-Identifier: MIT
// Shared Vulkan ICD / device bootstrap, host-memory IOSurface import, and CVPixelBuffer <-> VkFormat helpers
// for IntelXe VideoToolbox decoders (intelxeav1.c, vtdirect.c) and encoders (encoder/intelxevenc.c).
#ifndef INTELXE_VT_VK_COMMON_H
#define INTELXE_VT_VK_COMMON_H

#include <CoreVideo/CoreVideo.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define VT_VK_ANV_DEFAULT_PATH "/Library/GPUBundles/nvmtl/libvulkan_intel.dylib"
#define VT_VK_INTEL_VENDOR_ID 0x8086u
#define VT_VK_MAX_QUEUE_FAMILIES 16u

// ---------------------------------------------------------------------------------------------------------------------
// CVPixelBuffer <-> VkFormat mapping (4:2:0 biplanar 8-bit NV12 and 10-bit P010)

static inline int vt_cv_supports_420_depth(int luma, int chroma) {
	return (luma == 8 || luma == 10) && chroma == luma;
}

static inline int vt_cv_pixel_format_is_10bit(OSType cv_fmt) {
	return cv_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
	       cv_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
}

static inline int vt_cv_pixel_format_is_full_range(OSType cv_fmt) {
	return cv_fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
	       cv_fmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
}

static inline OSType vt_cv_pixel_format_420(int is_10bit, int is_full_range) {
	if (is_10bit)
		return is_full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
		                     : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
	return is_full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
	                     : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

static inline VkFormat vt_vk_format_for_420(int is_10bit) {
	return is_10bit ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
	                : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
}

static inline VkFormat vt_vk_format_from_cv_pixel_format(OSType cv_fmt) {
	switch (cv_fmt) {
	case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
	case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:
		return VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
	case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange:
		return VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16;
	default:
		return VK_FORMAT_UNDEFINED;
	}
}

static inline OSType vt_cv_pixel_format_from_vk_format(VkFormat vk_fmt, int is_full_range) {
	switch (vk_fmt) {
	case VK_FORMAT_G8_B8R8_2PLANE_420_UNORM:
		return vt_cv_pixel_format_420(0, is_full_range);
	case VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16:
		return vt_cv_pixel_format_420(1, is_full_range);
	default:
		return 0;
	}
}

static inline size_t vt_cv_pixel_format_plane_texel_bytes(OSType cv_fmt, int plane) {
	if (plane != 0 && plane != 1) return 0;
	switch (cv_fmt) {
	case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
	case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:
		return plane ? 2u : 1u;
	case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
	case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange:
		return plane ? 4u : 2u;
	default:
		return 0;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Mesa ANV ICD loader (reusing an already-loaded image with matching LC_UUID when present)

static inline int vt_vk_uuid_of_header(const struct mach_header_64 *mh, uint8_t out[16]) {
	if (!mh || mh->magic != MH_MAGIC_64) return 0;
	const uint8_t *p = (const uint8_t *)(mh + 1);
	for (uint32_t i = 0; i < mh->ncmds; i++) {
		const struct load_command *lc = (const struct load_command *)p;
		if (lc->cmd == LC_UUID) {
			memcpy(out, ((const struct uuid_command *)lc)->uuid, 16);
			return 1;
		}
		p += lc->cmdsize;
	}
	return 0;
}

static inline int vt_vk_uuid_of_file(const char *path, uint8_t out[16]) {
	uint8_t b[32768];
	const int fd = open(path, O_RDONLY);
	if (fd < 0) return 0;
	const ssize_t n = pread(fd, b, sizeof b, 0);
	close(fd);
	const struct mach_header_64 *mh = (const struct mach_header_64 *)b;
	if (n < (ssize_t)sizeof *mh || mh->magic != MH_MAGIC_64 || sizeof *mh + mh->sizeofcmds > (size_t)n) return 0;
	return vt_vk_uuid_of_header(mh, out);
}

static inline void *vt_vk_open_anv(const char *default_path, int allow_env_override,
                                   const char **resolved_path_out, PFN_vkGetInstanceProcAddr *gipa_out) {
	static const char leaf[] = "/libvulkan_intel.dylib";
	const char *path = NULL;
	if (allow_env_override) {
		const char *env = getenv("INTELXE_ANV");
		if (env && *env) path = env;
	}
	if (!path || !*path) path = (default_path && *default_path) ? default_path : VT_VK_ANV_DEFAULT_PATH;

	if (!getenv("MESA_LOG_LEVEL")) setenv("MESA_LOG_LEVEL", "error", 0);
	void *h = NULL;
	const char *loaded_path = path;
	uint8_t want[16], have[16];
	if (vt_vk_uuid_of_file(path, want)) {
		for (uint32_t i = 0; i < _dyld_image_count(); i++) {
			const char *n = _dyld_get_image_name(i);
			const size_t l = n ? strlen(n) : 0;
			if (l < sizeof leaf - 1 || strcmp(n + l - (sizeof leaf - 1), leaf)) continue;
			if (!vt_vk_uuid_of_header((const struct mach_header_64 *)_dyld_get_image_header(i), have) ||
			    memcmp(have, want, 16))
				continue;
			h = dlopen(n, RTLD_NOW | RTLD_NOLOAD);
			if (h) {
				loaded_path = n;
				break;
			}
		}
	}
	if (!h) h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (resolved_path_out) *resolved_path_out = loaded_path;
	if (gipa_out) *gipa_out = h ? (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr") : NULL;
	return h;
}

// ---------------------------------------------------------------------------------------------------------------------
// Vulkan instance, physical device, extension, queue-family, host-import, and device helpers

static inline int vt_vk_has_ext_name(const char *const *exts, int nexts, const char *name) {
	for (int i = 0; i < nexts; i++)
		if (exts[i] && !strcmp(exts[i], name)) return 1;
	return 0;
}

static inline int vt_vk_device_has_ext(const VkExtensionProperties *ep, uint32_t ne, const char *name) {
	for (uint32_t i = 0; i < ne; i++)
		if (!strcmp(ep[i].extensionName, name)) return 1;
	return 0;
}

static inline VkResult vt_vk_create_instance(PFN_vkGetInstanceProcAddr gipa, const char *app_name,
                                             uint32_t app_version, const char *engine_name, uint32_t engine_version,
                                             VkInstance *inst_out) {
	if (!gipa || !inst_out) return VK_ERROR_INITIALIZATION_FAILED;
	PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	if (!ci) return VK_ERROR_INITIALIZATION_FAILED;
	VkApplicationInfo ai = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = app_name,
		.applicationVersion = app_version,
		.pEngineName = engine_name,
		.engineVersion = engine_version,
		.apiVersion = VK_API_VERSION_1_3,
	};
	VkInstanceCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &ai,
	};
	return ci(&ici, NULL, inst_out);
}

// Picks a physical device from inst. If required_vendor_id != 0, requires matching vendorID (e.g. VT_VK_INTEL_VENDOR_ID).
// Returns 0 on success, -1 if no physical devices were enumerated, -2 if none matched required_vendor_id.
static inline int vt_vk_pick_physical_device(PFN_vkGetInstanceProcAddr gipa, VkInstance inst,
                                             uint32_t required_vendor_id, VkPhysicalDevice *pd_out,
                                             char *name_out, size_t name_cap, VkResult *vk_res_out) {
	if (vk_res_out) *vk_res_out = VK_ERROR_INITIALIZATION_FAILED;
	if (!gipa || !inst || !pd_out) return -1;
	PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
	if (!epd) return -1;
	VkPhysicalDevice pds[8];
	uint32_t n = required_vendor_id ? 8u : 1u;
	VkResult r = epd(inst, &n, pds);
	if (vk_res_out) *vk_res_out = r;
	if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || !n) return -1;

	if (!required_vendor_id) {
		*pd_out = pds[0];
		if (name_out && name_cap) {
			PFN_vkGetPhysicalDeviceProperties gp =
				(PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
			if (gp) {
				VkPhysicalDeviceProperties p;
				gp(pds[0], &p);
				strlcpy(name_out, p.deviceName, name_cap);
			} else {
				name_out[0] = '\0';
			}
		}
		return 0;
	}

	PFN_vkGetPhysicalDeviceProperties gp =
		(PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
	if (!gp) return -2;
	for (uint32_t i = 0; i < n; i++) {
		VkPhysicalDeviceProperties p;
		gp(pds[i], &p);
		if (p.vendorID == required_vendor_id) {
			*pd_out = pds[i];
			if (name_out && name_cap) strlcpy(name_out, p.deviceName, name_cap);
			return 0;
		}
	}
	return -2;
}

static inline uint32_t vt_vk_query_queue_families(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd,
                                                  VkQueueFamilyProperties2 qp[VT_VK_MAX_QUEUE_FAMILIES],
                                                  VkQueueFamilyVideoPropertiesKHR vp[VT_VK_MAX_QUEUE_FAMILIES]) {
	PFN_vkGetPhysicalDeviceQueueFamilyProperties2 qfp =
		(PFN_vkGetPhysicalDeviceQueueFamilyProperties2)gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties2");
	if (!qfp) return 0;
	uint32_t nq = 0;
	qfp(pd, &nq, NULL);
	if (nq > VT_VK_MAX_QUEUE_FAMILIES) nq = VT_VK_MAX_QUEUE_FAMILIES;
	for (uint32_t i = 0; i < nq; i++) {
		vp[i] = (VkQueueFamilyVideoPropertiesKHR){ .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR };
		qp[i] = (VkQueueFamilyProperties2){ .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2, .pNext = &vp[i] };
	}
	qfp(pd, &nq, qp);
	return nq;
}

static inline int vt_vk_is_dedicated_copy_family(VkQueueFlags fl) {
	return (fl & VK_QUEUE_TRANSFER_BIT) &&
	       !(fl & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT |
	               VK_QUEUE_VIDEO_ENCODE_BIT_KHR | VK_QUEUE_VIDEO_DECODE_BIT_KHR));
}

// A media device needs video, transfer and (for libavutil frame pools) compute.
// DeviceWaitIdle also drains every *unused* queue. On 7D55 the render queue's
// first submission at teardown can stall for the watchdog interval. Keep the
// device-wide wait, but don't create that queue on a verified split topology.
static inline int vt_vk_split_media_queues(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd,
                                            const VkQueueFamilyProperties2 *qp, uint32_t nq, VkQueueFlags video) {
	PFN_vkGetPhysicalDeviceProperties get = (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
	if (!get) return 0;
	VkPhysicalDeviceProperties props;
	get(pd, &props);
	if (props.vendorID != VT_VK_INTEL_VENDOR_ID || props.deviceID != 0x7d55) return 0;
	int compute = 0, copy = 0, codec = 0;
	for (uint32_t i = 0; i < nq; i++) {
		if (!qp[i].queueFamilyProperties.queueCount) continue;
		const VkQueueFlags fl = qp[i].queueFamilyProperties.queueFlags;
		if (fl & VK_QUEUE_GRAPHICS_BIT) {
			if (fl & video) return 0;
			continue;
		}
		if (fl & video) codec = 1;
		if (vt_vk_is_dedicated_copy_family(fl)) copy = 1;
		if ((fl & VK_QUEUE_COMPUTE_BIT) && (fl & VK_QUEUE_TRANSFER_BIT) &&
		    !(fl & (VK_QUEUE_VIDEO_DECODE_BIT_KHR | VK_QUEUE_VIDEO_ENCODE_BIT_KHR))) compute = 1;
	}
	return compute && copy && codec;
}

static inline void vt_vk_query_host_import_props(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd,
                                                 int query_host_import, VkDeviceSize *host_align_out,
                                                 float *ts_period_out, char *device_name_out, size_t name_cap) {
	if (host_align_out) *host_align_out = 0;
	if (ts_period_out) *ts_period_out = 0.0f;
	if (device_name_out && name_cap) device_name_out[0] = '\0';
	PFN_vkGetPhysicalDeviceProperties2 gp2 =
		(PFN_vkGetPhysicalDeviceProperties2)gipa(inst, "vkGetPhysicalDeviceProperties2");
	if (!gp2) return;
	VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT,
	};
	VkPhysicalDeviceProperties2 pp = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
		.pNext = query_host_import ? &hp : NULL,
	};
	gp2(pd, &pp);
	if (host_align_out) *host_align_out = query_host_import ? hp.minImportedHostPointerAlignment : 0;
	if (ts_period_out) *ts_period_out = pp.properties.limits.timestampPeriod;
	if (device_name_out && name_cap) strlcpy(device_name_out, pp.properties.deviceName, name_cap);
}

static inline VkResult vt_vk_create_device(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkPhysicalDevice pd,
                                           const void *features_pnext, const VkDeviceQueueCreateInfo *qci,
                                           uint32_t nqci, const char *const *exts, uint32_t nexts, VkDevice *dev_out) {
	PFN_vkCreateDevice cd = (PFN_vkCreateDevice)gipa(inst, "vkCreateDevice");
	if (!cd) return VK_ERROR_INITIALIZATION_FAILED;
	VkDeviceCreateInfo dci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext = features_pnext,
		.queueCreateInfoCount = nqci,
		.pQueueCreateInfos = qci,
		.enabledExtensionCount = nexts,
		.ppEnabledExtensionNames = exts,
	};
	return cd(pd, &dci, NULL, dev_out);
}

static inline void vt_vk_destroy_device_and_instance(PFN_vkGetInstanceProcAddr gipa, VkInstance inst, VkDevice dev,
                                                     int wait_idle) {
	if (!gipa || !inst) return;
	if (dev) {
		if (wait_idle) {
			PFN_vkDeviceWaitIdle wi = (PFN_vkDeviceWaitIdle)gipa(inst, "vkDeviceWaitIdle");
			if (wi) wi(dev);
		}
		PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)gipa(inst, "vkDestroyDevice");
		if (dd) dd(dev, NULL);
	}
	PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
	if (di) di(inst, NULL);
}

// Imports an aligned host pointer (IOSurface pages) into a VkBuffer + VkDeviceMemory via VK_EXT_external_memory_host.
typedef struct {
	PFN_vkGetMemoryHostPointerPropertiesEXT host_props;
	PFN_vkCreateBuffer create_buffer;
	PFN_vkDestroyBuffer destroy_buffer;
	PFN_vkGetBufferMemoryRequirements reqs;
	PFN_vkAllocateMemory alloc;
	PFN_vkFreeMemory free_mem;
	PFN_vkBindBufferMemory bind;
} VtVkHostImportFns;

static inline int vt_vk_import_host_buffer(VkDevice dev, const VtVkHostImportFns *fn, void *base, VkDeviceSize size,
                                           VkDeviceSize align, VkBufferUsageFlags usage,
                                           VkBuffer *buf_out, VkDeviceMemory *mem_out) {
	if (!base || !size || !align || ((uintptr_t)base % align)) return -1;
	size = (size + align - 1) / align * align;
	VkMemoryHostPointerPropertiesEXT hpp = { .sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT };
	if (fn->host_props(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, base, &hpp) != VK_SUCCESS ||
	    !hpp.memoryTypeBits)
		return -1;
	VkExternalMemoryBufferCreateInfo ebi = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
		.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
	};
	VkBufferCreateInfo bci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.pNext = &ebi,
		.size = size,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	VkBuffer buf = VK_NULL_HANDLE;
	VkDeviceMemory mem = VK_NULL_HANDLE;
	if (fn->create_buffer(dev, &bci, NULL, &buf) != VK_SUCCESS) return -1;
	VkMemoryRequirements mr;
	fn->reqs(dev, buf, &mr);
	const uint32_t bits = mr.memoryTypeBits & hpp.memoryTypeBits;
	if (!bits) {
		fn->destroy_buffer(dev, buf, NULL);
		return -1;
	}
	VkImportMemoryHostPointerInfoEXT imp = {
		.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
		.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
		.pHostPointer = base,
	};
	VkMemoryAllocateInfo mai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.pNext = &imp,
		.allocationSize = size,
		.memoryTypeIndex = (uint32_t)__builtin_ctz(bits),
	};
	if (fn->alloc(dev, &mai, NULL, &mem) != VK_SUCCESS) {
		fn->destroy_buffer(dev, buf, NULL);
		return -1;
	}
	if (fn->bind(dev, buf, mem, 0) != VK_SUCCESS) {
		fn->destroy_buffer(dev, buf, NULL);
		fn->free_mem(dev, mem, NULL);
		return -1;
	}
	*buf_out = buf;
	*mem_out = mem;
	return 0;
}

#endif // INTELXE_VT_VK_COMMON_H
