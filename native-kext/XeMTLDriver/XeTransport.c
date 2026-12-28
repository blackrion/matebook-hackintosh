// SPDX-License-Identifier: MIT
#include "XeTransport.h"
// The larger layout reserves D32 space while retaining 1 MiB RT alignment.
#define NM_TWO_LAYERS
#include "xe_submit/render_batch.h"
#include "xe_submit/compute_batch.h"
#include <pthread.h>

// xe_live.h has one translation-unit-local port. Serialize its entire lifetime.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static bool connectGPU(void) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXe"));
    if (!s) return false;
    kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0, &g_conn);
    IOObjectRelease(s);
    if (kr) return false;
    uint64_t pci[8];
    uint32_t count = 8;
    if (!IOConnectCallScalarMethod(g_conn, 1, NULL, 0, pci, &count) && count >= 3 && pci[0] == 0x8086 &&
        pci[1] == 0x7d55)
        return true;
    IOServiceClose(g_conn);
    return false;
}

static bool available(void) {
    if (!audit_passed(audit_loaded_images())) return false;
    pthread_mutex_lock(&lock);
    bool ok = connectGPU();
    if (ok) IOServiceClose(g_conn);
    pthread_mutex_unlock(&lock);
    return ok;
}

#include "Timing.inc"
#include "Draw.inc"

static uint64_t address(unsigned i, bool mrt, unsigned target) { return BASE + target + i * (mrt ? RT_BYTES : 1u << 24); }

#include "Copy.inc"

typedef struct { unsigned rows; bool srcTile, dstTile; } XeCopy;

typedef struct {
    const nm_pipeline *pipeline;
    const nm_bindings *resources;
    const void *arena;
    void *depth;
    unsigned count;
} GenericJob;

static bool submit(const nm_intel_cs_binary_t *cs, const XeBinding *bindings, unsigned groups,
                   const nm_render_program *render, bool tiled, const XeDraw *draw, const XeCopy *copy, unsigned layers, const void *indirect, unsigned pitch, bool lu, const GenericJob *job) {
    if ((pitch && !cs) || (!cs && !copy && !job && (!draw || !render))) return false;
    bool array=cs && !cs->num_buffers && (groups==4 || layers);
    bool arguments=cs && cs->num_buffers==1 && cs->local_size[0]==64;
    bool video=draw && draw->video;
    bool graph=draw && draw->producer;
    bool sampleArray=draw && draw->array;
    bool ok = false, mapped = false;
    bool mrt = draw && draw->second, ci = pitch != 0;
    bool storage = (ci && cs->num_buffers == 2) || (cs && !cs->num_buffers);
    bool glass = draw && draw->glassUniforms;
    const nm_render_program *resolve = draw ? draw->resolve : NULL;
    unsigned syncOffset = graph ? XeGraphOffset+SYNC : glass ? XeGlassSync : SYNC;
    unsigned target = (array || sampleArray) ? TEX : glass ? XeGlassTarget : resolve ? XeMSAATarget : draw && draw->hdr ? XeHDRTarget : draw && draw->quartz ? XeQuartzTarget : RT;
    unsigned imported = 0, count = video || copy || mrt || ci || sampleArray || graph ? 2 : 1;
    bool computeEngine = job ? job->pipeline->reflection.compute : cs!=NULL;
    if (job) { target=XeRT; count=job->count; mrt=count>1; }
    // Reduction and histogram both bind slots 0 and 2, with no dummy slot 1.
    uint32_t columnParams[3];
    if (lu) {
        memcpy(columnParams,bindings[2].pages,sizeof(columnParams));
        if (!columnParams[0] || columnParams[0]>2048 || columnParams[1]!=1 || columnParams[2]!=8)
            return false;
        count=2;
    } else if (ci) count=2;
    else if (arguments) count=3;
    else if (cs && !storage && cs->num_buffers!=1) count = bindings[2].pages ? 3 : 2;
    uint32_t bo = 0;
    uint8_t *mem = NULL;
    struct drm_xe_vm_create vm = {0};
    struct drm_xe_engine_class_instance engine = {
        .engine_class = copy ? DRM_XE_ENGINE_CLASS_COPY :
                        computeEngine ? DRM_XE_ENGINE_CLASS_COMPUTE : DRM_XE_ENGINE_CLASS_RENDER};
    struct drm_xe_exec_queue_create q = {.width = 1, .num_placements = 1, .instances = (uintptr_t)&engine};
    pthread_mutex_lock(&lock);
    if (!connectGPU()) goto unlock;
    if (xe_ioctl(DRM_IOCTL_XE_VM_CREATE, &vm)) goto done;
    q.vm_id = vm.vm_id;
    bo = xe_bo_create(target);
    if (!bo || !(mem = xe_bo_map(bo, target)) || xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_MAP, bo, BASE, target))
        goto done;
    mapped = true;
    memset(mem, 0, target);
    size_t bytes;
    if (job) {
        memcpy(mem, job->arena, target);
        nm_status result=nm_encode(job->pipeline,job->resources,mem,target,&bytes);
        if (result!=NM_OK) {
            fprintf(stderr,"nm_encode failed (%d)\n",result);
            goto done;
        }
        printf("nm_encode %s bytes=%zu\n",computeEngine ? "CCS0" : "RCS0",bytes);
    } else if (copy) bytes = encodeCopy(mem, copy->rows, copy->srcTile, copy->dstTile);
    else if (cs) {
        memcpy(mem + VS_OFFSET, cs->binary, cs->binary_size);
        if (layers) {
            if (!xeVolume(mem,NULL,layers==6)) goto done;
            *(uint32_t *)(mem+STATE+NM_CS_TABLE+4)=SURFACE;
        } else if (storage && !bind_storage_2d(mem,array)) goto done;
        uint64_t va[3] = {};
        if (arguments) {
            // Snapshot the validated AIR64 record before the GPU can dereference it.
            memcpy(mem+32768,bindings[0].pages,24);
            va[0]=BASE+32768;
        } else if (ci) {
            const uint32_t params[] = {256, pitch, 1024};
            memcpy(mem + 32768, params, sizeof(params));
            va[0] = BASE + 32768;
            if (!storage) va[2] = address(0,false,target) + bindings[0].offset;
            va[1] = address(1, false, target) + bindings[1].offset;
        } else if (lu) {
            memcpy(mem+32768,columnParams,sizeof(columnParams));
            va[0]=address(0,false,target);
            va[1]=address(1,false,target);
            va[2]=BASE+32768;
        } else if (!storage)
            for (unsigned i = 0; i < count; i++)
                va[count == 2 && i == 1 ? 2 : i] = address(i, false, target) + bindings[i].offset;
        if (array) {
            const uint32_t grid[]={4,128,4};
            if (indirect) {
                memcpy(mem+SYNC+64,indirect,sizeof(grid));
                if (memcmp(mem+SYNC+64,grid,sizeof(grid))) goto done;
            }
            bytes=emit_compute_grid((uint32_t *)mem,cs,BASE+VS_OFFSET,0,0,0,
                BASE+SYNC+8,groups,layers ? 64 : 128,BASE+STATE,layers ?: 4,indirect ? BASE+SYNC+64 : 0);
        } else bytes = emit_compute_batch((uint32_t *)mem, cs, BASE + VS_OFFSET, va[0], va[1], va[2],
                                   BASE + SYNC + 8, groups, (storage || ci) ? SIDE : 1, storage ? BASE + STATE : 0);
    } else {
        const nm_render_program *first=graph ? draw->producer : render;
        memcpy(mem + VS_OFFSET, first->vs_code, first->vs.base.base.program_size);
        memcpy(mem + FS_OFFSET, first->fs_code, first->fs.base.program_size);
        if (!video && !graph && !draw->array && !glass && draw->texture && !draw->hdr && !draw->quartz) memcpy(mem + TEX, draw->texture, TEX_SIDE * TEX_SIDE * 4);
        if (draw->vertex) memcpy(mem + NM_BUFFER_VA(0) - BASE, draw->vertex, draw->sky ? 96 : 32);
        if (draw->uniform) memcpy(mem + NM_BUFFER_VA(1) - BASE, draw->uniform, draw->sky ? 64 : 16);
        if (video) bytes=encodeVideo(mem,render,tiled,draw);
        else if (draw->array) {
            // Both surfaces are imported. Reuse the CCS0 pages at TEX and
            // place the color attachment at RT, beyond the command BO.
            _Static_assert(TEX+RT_BYTES<=RT,"overlapping array and render target");
            bytes=draw->layers ? xeVolume(mem,render,draw->layers==6) : build_batch(mem,render,false,draw->indirect ? ARRAY_INDIRECT : ARRAY_DIRECT,NULL,NULL);
            if (draw->indirect) {
                const uint32_t quad[]={4,1,0,0};
                memcpy(mem+SYNC+64,draw->indirect,sizeof(quad));
                if (memcmp(mem+SYNC+64,quad,sizeof(quad))) goto done;
            }
        } else bytes = glass ? xeGlass(mem, render, draw) :
                resolve ? xeMSAA(mem, render, false) : draw->hdr ? xeHDR(mem, render, draw->texture) :
                draw->quartz ? xeQuartz(mem, render, draw->texture) : encodeDraw(mem, render, tiled, draw);
    }
    if (!instrument(mem,bytes,syncOffset,computeEngine)) goto done;
    cpu_clflush_range(mem, target);
    uint64_t va[4];
    for (unsigned i=0;i<count;++i)
        va[i]=graph ? BASE+(i ? XeGraphInput : XeGraphOutput) : arguments && i ? argumentVA(i-1) : sampleArray ? BASE+(i ? TEX : draw->layers ? 0x30000 : RT) : address(i,mrt || video,target);
    if (arguments) imported=1;
    for (; imported < count; imported++) {
        XeBinding r = bindings[imported];
        if (!r.pages || ((uintptr_t)r.pages & 4095) || !r.length || (r.length & 4095) ||
            r.length > (1u << 24))
            goto done;
        struct drm_xe_vm_bind b = {.vm_id = vm.vm_id, .num_binds = 1};
        b.bind.op = DRM_XE_VM_BIND_OP_MAP_USERPTR;
        b.bind.userptr = (uintptr_t)r.pages;
        b.bind.addr = va[imported];
        b.bind.range = r.length;
        b.bind.pat_index = 3;
        cpu_clflush_range(r.pages, r.length);
        if (xe_ioctl(DRM_IOCTL_XE_VM_BIND, &b)) goto done;
    }
    if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_CREATE, &q)) goto done;
    volatile uint64_t *sync = (volatile uint64_t *)(mem + syncOffset);
    struct drm_xe_sync uf = {.type = DRM_XE_SYNC_TYPE_USER_FENCE,
                             .flags = DRM_XE_SYNC_FLAG_SIGNAL,
                             .addr = BASE + syncOffset,
                             .timeline_value = 0x55aa0002};
    struct drm_xe_exec ex = {.exec_queue_id = q.exec_queue_id,
                             .num_syncs = 1,
                             .syncs = (uintptr_t)&uf,
                             .address = BASE + BATCH,
                             .num_batch_buffer = 1};
    struct drm_xe_wait_user_fence wait = {.addr = (uintptr_t)sync,
                                          .op = DRM_XE_UFENCE_WAIT_OP_EQ,
                                          .value = uf.timeline_value,
                                          .mask = ~0ull,
                                          .timeout = 2000000000ll,
                                          .exec_queue_id = q.exec_queue_id};
    for (unsigned pass = 0; pass < (resolve ? 2u : 1u); ++pass) {
        if (pass) {
            // Retire EDGE before reusing command pages. Keep all four samples resident.
            memset(mem, 0, SYNC + 4096);
            memcpy(mem + VS_OFFSET, resolve->vs_code, resolve->vs.base.base.program_size);
            memcpy(mem + FS_OFFSET, resolve->fs_code, resolve->fs.base.program_size);
            bytes = xeMSAA(mem, resolve, true);
            if (!instrument(mem,bytes,syncOffset,computeEngine)) goto done;
            cpu_clflush_range(mem, SYNC + 4096);
            wait.value = ++uf.timeline_value;
            wait.timeout = 2000000000ll;
        }
        struct drm_xe_query_engine_cycles anchor={0};
        unsigned hz;
        if (!queryClock(engine,&anchor,&hz)) goto done;
        double start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)*1e-9;
        if (xe_ioctl(DRM_IOCTL_XE_EXEC,&ex)) goto done;
        double submitted=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)*1e-9;
        if (xe_ioctl(DRM_IOCTL_XE_WAIT_USER_FENCE,&wait)) goto done;
        cpu_clflush_range(sync, 64);
        // Unsigned low-word deltas span the bounded fence interval even
        // across rollover. Reject missing or stale writes before publication.
        uint32_t ticks[2];
        memcpy(ticks,mem+syncOffset+16,sizeof(ticks));
        double origin=(anchor.cpu_timestamp+anchor.cpu_delta/2)*1e-9;
        double first=origin+(uint32_t)(ticks[0]-anchor.engine_cycles)/(double)hz;
        double last=origin+(uint32_t)(ticks[1]-anchor.engine_cycles)/(double)hz;
        const double observed=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)*1e-9;
        // A preempted clock query can give a poor midpoint. Re-anchor both
        // samples from the other side of the fence, preserving the original
        // CPU bounds and GPU duration. Never clamp timestamps to fit.
        if (first>=start && last>first && last>observed) {
            struct drm_xe_query_engine_cycles after={0};
            unsigned rate;
            if (!queryClock(engine,&after,&rate) || rate!=hz ||
                after.engine_cycles<anchor.engine_cycles ||
                after.engine_cycles-anchor.engine_cycles>UINT32_MAX) goto done;
            double end=(after.cpu_timestamp+after.cpu_delta/2)*1e-9;
            first=end-(uint32_t)(after.engine_cycles-ticks[0])/(double)hz;
            last=end-(uint32_t)(after.engine_cycles-ticks[1])/(double)hz;
        }
        if (first<start || last<=first || last>observed) {
            fprintf(stderr,"Invalid GPU interval %x..%x @%u anchor=%llx relative=%g..%g\n",
                    ticks[0],ticks[1],hz,anchor.engine_cycles,first-start,last-start);
            goto done;
        }
        if (currentTimes) {
            if (!currentTimes->gpuStart) {
                currentTimes->kernelStart=start;
                currentTimes->gpuStart=first;
            }
            currentTimes->kernelEnd=submitted;
            currentTimes->gpuEnd=last;
        }
        printf("8086:7D55 %s PAT3 user_fence=%llx postsync=%llx\n", copy ? "BCS0" : computeEngine ? "CCS0" : "RCS0", sync[0], sync[1]);
        if (sync[0] != uf.timeline_value || sync[1] != POST) goto done;
    }
    ok = true;
    for (unsigned i = 0; i < count; i++)
        cpu_clflush_range(bindings[i].pages, bindings[i].length);
    if (ok && draw && draw->stencil) {
        cpu_clflush_range(mem + Z_OFFSET, SIDE*SIDE);
        memcpy(draw->stencil, mem + Z_OFFSET, SIDE*SIDE);
    }
    if (ok && (job ? job->depth!=NULL : mrt)) {
        cpu_clflush_range(mem + Z_OFFSET, RT_BYTES);
        memcpy(job ? job->depth : draw->depth, mem + Z_OFFSET, RT_BYTES);
    }
done:
    if (q.exec_queue_id) {
        struct drm_xe_exec_queue_destroy d = {.exec_queue_id = q.exec_queue_id};
        if (xe_ioctl(DRM_IOCTL_XE_EXEC_QUEUE_DESTROY, &d)) ok = false;
    }
    while (imported > (arguments ? 1u : 0u)) {
        --imported;
        if (xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, va[imported],
                          bindings[imported].length))
            ok = false;
    }
    if (mapped && xe_vm_bind_bo(vm.vm_id, DRM_XE_VM_BIND_OP_UNMAP, 0, BASE, target)) ok = false;
    xe_bo_unmap(bo, mem);
    xe_bo_close(bo);
    if (vm.vm_id) {
        struct drm_xe_vm_destroy d = {.vm_id = vm.vm_id};
        if (xe_ioctl(DRM_IOCTL_XE_VM_DESTROY, &d)) ok = false;
    }
    IOServiceClose(g_conn);
unlock:
    pthread_mutex_unlock(&lock);
    return ok;
}

static bool convert(const nm_intel_cs_binary_t *c, XeBinding dst, XeBinding src, unsigned pitch) {
    if (!c->validated || c->scratch_bytes || c->push_size || !c->uses_inline_data ||
        (c->num_buffers!=2 && c->num_buffers!=3) || c->binary_size>STATE-VS_OFFSET ||
        c->prog_offset>=c->binary_size || c->local_size[0]!=32 ||
        c->local_size[1]!=1 || c->local_size[2]!=1) return false;
    XeBinding pair[]={dst,src};
    return submit(c,pair,2,NULL,false,NULL,NULL,0,NULL,pitch,false,NULL);
}

static bool dispatchCompute(const nm_intel_cs_binary_t *c, const XeBinding b[3], unsigned groups, unsigned layers, const void *indirect, bool lu) {
    bool ci = c->num_buffers == 2;
    if (!groups || groups > 65536 || !c->binary_size || c->binary_size > (ci ? STATE - VS_OFFSET : 4096) ||
        (ci && groups != 2) ||
        c->prog_offset >= c->binary_size || !c->validated || c->scratch_bytes ||
        (c->num_buffers ? (!c->uses_inline_data || (!ci && c->num_buffers != 3 && c->num_buffers != 1)) : (groups != 8 && groups != 4 && !(groups==2 && (layers==6 || layers==8)))) || c->push_size ||
        c->local_size[0] != (c->num_buffers == 3 || (c->num_buffers==1 && groups==64) ? 64u : 32u) || c->local_size[1] != 1 || c->local_size[2] != 1)
        return false;
    return submit(c, b, groups, NULL, false, NULL, NULL, layers, indirect,0,lu,NULL);
}

static bool compute(const nm_intel_cs_binary_t *c, const XeBinding b[3], unsigned groups, unsigned layers, const void *indirect) {
    return dispatchCompute(c,b,groups,layers,indirect,false);
}
static bool column(const nm_intel_cs_binary_t *c, const XeBinding b[3]) {
    return dispatchCompute(c,b,64,0,NULL,true);
}

static bool render(const nm_render_program *p, void *pixels, bool tiled, const XeDraw *d) {
    _Static_assert(RT==XeGraphInput && XeGraphInput+RT_BYTES<=XeGraphOutput,"graph layout");
    if (d->producer) {
        const nm_render_program *a=d->producer;
        if (!tiled || !a->vs.uses_vertexid || a->sampled || a->vs.base.base.program_size>4096 ||
            a->fs.base.program_size>4096 || a->fs.prog_offset_16>=a->fs.base.program_size ||
            a->fs.prog_offset_16%64 || a->vs.base.base.total_scratch || a->fs.base.total_scratch ||
            a->fs.num_varying_inputs || pixels==d->texture) return false;
    }
    bool mrt = d->second != NULL;
    if (p->dual_texture != (d->video || d->glassUniforms) || p->multisample != !!d->resolve ||
        (d->glassUniforms && (d->analytic==!!d->sdf || !d->opacity || !d->texture || mrt || tiled)) ||
        (d->resolve && (mrt || tiled || d->texture))) return false;
    if (mrt != p->vs.uses_instanceid || mrt != !!d->depth || mrt != !!d->count) return false;
    if (!p->vs.uses_vertexid || !p->vs.base.urb_read_length || p->sampled != !!d->texture ||
        ((d->texture || mrt) && tiled && !d->producer && !d->video) || (!!d->vertex != !!d->uniform) || !p->vs.base.base.program_size ||
        p->vs.base.base.program_size > 4096 || p->fs.base.program_size > (d->analytic ? 64912u : d->sdf ? 30400u : 4096u) || !p->fs.dispatch_16 ||
        p->fs.prog_offset_16 >= p->fs.base.program_size || p->fs.prog_offset_16 % 64 ||
        p->fs.num_varying_inputs != (mrt || d->sky ? 1
                                     : d->texture && !d->video && !d->hdr && !d->quartz && !d->array ? 2
                                                   : 0) ||
        p->vs.base.base.total_scratch || p->fs.base.total_scratch)
        return false;
    XeBinding target[] = {{pixels, d->hdr ? 2*RT_BYTES : RT_BYTES, 0},
                          {(d->video || d->array || d->producer) ? (void *)d->texture : d->second, d->video ? d->videoBytes : d->layers ? 131072u : RT_BYTES, 0}};
    return submit(NULL, target, 0, p, tiled, d, NULL,0,NULL,0,false,NULL);
}

static bool blit(XeBinding a, XeBinding b, unsigned rows, bool src, bool dst) {
    if (!rows || rows>SIDE || ((src || dst) && rows!=SIDE) ||
        a.length<rows*1024 || b.length<rows*1024 || a.pages==b.pages) return false;
    XeBinding pair[] = {a,b};
    XeCopy layout = {rows,src,dst};
    return submit(NULL,pair,0,NULL,false,NULL,&layout,0,NULL,0,false,NULL);
}

static bool offline(void) { return false; }
const XeTransport XeOffline = {.available = offline};
static bool generic(const nm_pipeline *p,const nm_bindings *b,const void *arena,
                    const XeBinding *out,unsigned count,void *depth) {
    if (!p || !b || !arena || !out || !count || count>4) return false;
    GenericJob job={p,b,arena,depth,count};
    return submit(NULL,out,0,NULL,false,NULL,NULL,0,NULL,0,false,&job);
}
const XeTransport XePrototype = {.generic=generic, .available = available, .blit = blit, .convert = convert, .compute = compute, .column = column, .render = render};

static bool standardAvailable(void) {
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("XeGraphics"));
    if (!service) return false;
    bool ok = IOObjectConformsTo(service, "IOAccelerator");
    IOObjectRelease(service);
    return ok;
}

// Packet transport only. No speculative translation of Metal shaders
// to undocumented IOAccelNewResourceArgs or CommandQueueSubmitArgs.
const XeTransport XeIOAccelerator = {
    .available = standardAvailable, .handshake = xeHandshake, .exchange = xeExchange};

#ifndef XE_ENCODER_FIXTURES
#include "NativeCompile.inc"
#endif
