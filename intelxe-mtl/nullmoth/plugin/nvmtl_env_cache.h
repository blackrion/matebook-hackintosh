/*
 * nvmtl_env_cache.h - single-parse cache for hot-path process environment knobs.
 *
 * Initialized lazily via dispatch_once on first hot-path read, strictly after
 * __attribute__((constructor)) nvmtl_conf_knobs() has merged nvrm610.conf and
 * applied release environment filtering. Variables dynamically toggled by host
 * tests (NVMTL_SCANOUT_TILE4, NVMTL_NO_SURFACE_SHARE, NVMTL_PLACED_NO_CCS,
 * NVMTL_NO_SIZEQUERY_CACHE, NVMTL_VKPCACHE, NVMTL_NO_VKPCACHE, etc.) remain
 * live-read at their call sites.
 */
#ifndef NVMTL_ENV_CACHE_H
#define NVMTL_ENV_CACHE_H

#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    bool is_windowserver;
    bool yuv422_off;           /* NVMTL_YUV422=0* */
    bool uma_host_v3;          /* NVMTL_UMA_HOST_V3=0 disables creator-marked non-display views */
    bool no_twinmemo;          /* NVMTL_NO_TWINMEMO set */
    bool no_twinurl;           /* NVMTL_NO_TWINURL set */
    bool no_nocopy;            /* NVMTL_NO_NOCOPY set */
    bool no_sampler_contract;  /* NVMTL_NO_SAMPLER_CONTRACT set */
    bool no_heap_alias;        /* NVMTL_NO_HEAP_ALIAS set */
    bool no_gl_bridge;         /* NVMTL_NO_GL_BRIDGE set */
    bool cl_refl_trace;        /* NVMTL_CL_REFL_TRACE set */
    bool spvcache_off;         /* NVMTL_SPVCACHE_OFF set */
    bool reflect;              /* NVMTL_REFLECT set */
    bool no_lazyair;           /* NVMTL_NO_LAZYAIR set */
    bool no_native_bc;         /* NVMTL_NO_NATIVE_BC=1 restores eager LLVM indexing */
    bool idxcache_off;         /* NVMTL_IDXCACHE_OFF set */
    bool no_libmemo;           /* NVMTL_NO_LIBMEMO set */
    bool fccache_off;          /* NVMTL_FCCACHE_OFF set */
    bool no_pack_fc;           /* NVMTL_NO_PACK_FC=1 */
    bool reflcache_off;        /* NVMTL_REFLCACHE_OFF set */
    bool linkcache_off;        /* NVMTL_LINKCACHE_OFF set */
    bool sampcache_off;        /* NVMTL_SAMPCACHE_OFF set */
    bool no_kernel_stage_in;   /* NVMTL_NO_KERNEL_STAGE_IN set */
    bool tess_order_flip;      /* NVMTL_TESS_ORDER_FLIP=1* */
    const char *tile_dump;       /* NVMTL_TILE_DUMP */
    const char *fc_spec_dump;    /* NVMTL_FC_SPEC_DUMP */
    const char *xlate_fail_dump; /* NVMTL_XLATE_FAIL_DUMP */
    const char *link_dump;       /* NVMTL_LINK_DUMP */
    const char *fc_dump_all;     /* NVMTL_FC_DUMP_ALL */
    const char *fc_fail_dump;    /* NVMTL_FC_FAIL_DUMP */
    const char *mesh_dump;       /* NVMTL_MESH_DUMP */
    const char *pc_dump_dir;     /* NVMTL_PC_DUMP_DIR */
    const char *skip_fs;         /* NVMTL_SKIP_FS */
    const char *spv_dump;        /* NVMTL_SPV_DUMP */
} nvmtl_hot_env;

static inline const char *nvmtl_env_nonempty(const char *name)
{
    const char *v = getenv(name);
    return (v && *v) ? v : NULL;
}

static inline const nvmtl_hot_env *nvmtl_hot_env_get(void)
{
    static nvmtl_hot_env cached;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *prog = getprogname();
        cached.is_windowserver = prog && !strcmp(prog, "WindowServer");

        const char *e = getenv("NVMTL_YUV422");
        cached.yuv422_off = (e && e[0] == '0');

        e = getenv("NVMTL_UMA_HOST_V3");
        cached.uma_host_v3 = !e || !strcmp(e, "1");

        cached.no_twinmemo = getenv("NVMTL_NO_TWINMEMO") != NULL;
        cached.no_twinurl = getenv("NVMTL_NO_TWINURL") != NULL;
        cached.no_nocopy = getenv("NVMTL_NO_NOCOPY") != NULL;
        cached.no_sampler_contract = getenv("NVMTL_NO_SAMPLER_CONTRACT") != NULL;
        cached.no_heap_alias = getenv("NVMTL_NO_HEAP_ALIAS") != NULL;
        cached.no_gl_bridge = getenv("NVMTL_NO_GL_BRIDGE") != NULL;
        cached.cl_refl_trace = getenv("NVMTL_CL_REFL_TRACE") != NULL;
        cached.spvcache_off = getenv("NVMTL_SPVCACHE_OFF") != NULL;
        cached.reflect = getenv("NVMTL_REFLECT") != NULL;
        cached.no_lazyair = getenv("NVMTL_NO_LAZYAIR") != NULL;
        e = getenv("NVMTL_NO_NATIVE_BC");
        cached.no_native_bc = e && !strcmp(e, "1");
        cached.idxcache_off = getenv("NVMTL_IDXCACHE_OFF") != NULL;
        cached.no_libmemo = getenv("NVMTL_NO_LIBMEMO") != NULL;
        cached.fccache_off = getenv("NVMTL_FCCACHE_OFF") != NULL;
        e = getenv("NVMTL_NO_PACK_FC");
        cached.no_pack_fc = e && !strcmp(e, "1");
        cached.reflcache_off = getenv("NVMTL_REFLCACHE_OFF") != NULL;
        cached.linkcache_off = getenv("NVMTL_LINKCACHE_OFF") != NULL;
        cached.sampcache_off = getenv("NVMTL_SAMPCACHE_OFF") != NULL;
        cached.no_kernel_stage_in = getenv("NVMTL_NO_KERNEL_STAGE_IN") != NULL;

        e = getenv("NVMTL_TESS_ORDER_FLIP");
        cached.tess_order_flip = (e && e[0] == '1');

        cached.tile_dump = nvmtl_env_nonempty("NVMTL_TILE_DUMP");
        cached.fc_spec_dump = nvmtl_env_nonempty("NVMTL_FC_SPEC_DUMP");
        cached.xlate_fail_dump = nvmtl_env_nonempty("NVMTL_XLATE_FAIL_DUMP");
        cached.link_dump = nvmtl_env_nonempty("NVMTL_LINK_DUMP");
        cached.fc_dump_all = nvmtl_env_nonempty("NVMTL_FC_DUMP_ALL");
        cached.fc_fail_dump = nvmtl_env_nonempty("NVMTL_FC_FAIL_DUMP");
        cached.mesh_dump = nvmtl_env_nonempty("NVMTL_MESH_DUMP");
        cached.pc_dump_dir = nvmtl_env_nonempty("NVMTL_PC_DUMP_DIR");
        cached.skip_fs = nvmtl_env_nonempty("NVMTL_SKIP_FS");
        cached.spv_dump = nvmtl_env_nonempty("NVMTL_SPV_DUMP");
    });
    return &cached;
}

#endif
