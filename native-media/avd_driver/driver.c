// SPDX-License-Identifier: MIT
#include "transport.h"
#include "../vdbox/encode_pak.h"
#include "../vdbox/av1_avp.h"
#include "../vdbox/vebox.h"
#include "../vdbox/hevc_hcp.h"
#include "../vdbox/xe_lpm.h"
#include <stdlib.h>
#include <string.h>

typedef struct driver driver;
typedef struct context context;
typedef struct event event;
typedef struct {
    uintptr_t unused[2];
    int (*init)(context *, const avd_context_prefix *);
    uintptr_t reserved[2];
    int (*exec)(context *, const avd_command *, void **);
} methods;
_Static_assert(offsetof(methods, init) == 16 && offsetof(methods, exec) == 40, "context ABI");
struct context {
    const methods *ops;
    driver *owner;
    avd_context_prefix desc;
    uint32_t offline[MFX_SHORT_WORDS];
    _Static_assert(MFX_SHORT_WORDS >= AVP_WORDS && MFX_SHORT_WORDS >= VEBOX_WORDS, "offline storage");
    size_t words;
    uint32_t value;
};
typedef struct { uint32_t id, sequence; } engine;
struct event {
    engine *source;
    unsigned status;
    IOSurfaceRef surface;
    xe_job *job;
    bool uses_output;
    event *next;
};
typedef struct {
    avd_input input;
    uint32_t services[32];
    xe_caps caps;
    driver *drivers;
} state;
typedef struct { void *items[XE_LIMIT]; size_t bytes; } pool;
struct driver {
    state *parent;
    driver *next;
    engine engines[3];
    context *contexts[XE_LIMIT];
    pool raw[2];
    IOSurfaceRef textures[28];
    event *events;
    xe_device *device;
    uint32_t value;
};

static const xe_caps supported = {
    3, { XE_RENDER, XE_MFX, XE_VEBOX }, 0x24,
    {{1, 0x200}, {0x20, 0x40}, {0x20, 0x80}, {1, 0x800}}
};

static engine *lookup(driver *d, uint32_t id) {
    for (unsigned i = 0; i < 3; i++)
        if (d->engines[i].id == id) return &d->engines[i];
    return NULL;
}

static int create_driver(void **out, avd_driver_create *args) {
    if (!out) return 5;
    *out = NULL;
    if (!args || !args->accelerator || args->selector >= 32) return 5;
    state *s = args->accelerator->private_data;
    if (!s || !(s->input.mask & (1u << args->selector))) return 5;
    uint32_t service = s->services[args->selector];
    if (service != XE_OFFLINE && service != XE_LIVE) return 5;
    driver *d = calloc(1, sizeof(*d));
    if (!d) return 7;
    if (service == XE_LIVE && !(d->device = xe_open())) { free(d); return 1; }
    for (unsigned i = 0; i < 3; i++) d->engines[i].id = supported.ids[i];
    d->parent = s;
    d->next = s->drivers;
    s->drivers = d;
    *out = d;
    return 0;
}

static int allocate_raw(void *handle, xe_raw *r) {
    driver *d = handle;
    if (!d || !r || (r->type && r->type != 5) || r->tag != XE_RAW || r->planes != 1 ||
        !r->items || !r->count || r->count > XE_LIMIT || !r->bytes ||
        r->bytes > (64u << 20) / r->count) return 5;
    pool *p = &d->raw[r->type != 0];
    if (p->items[0]) return 5;
    for (unsigned i = 0; i < r->count; i++) {
        if (r->type == 5) {
            void *page = NULL;
            if (!posix_memalign(&page, 4096, r->bytes))
                p->items[i] = memset(page, 0, r->bytes);
        } else p->items[i] = calloc(1, r->bytes);
        if (!p->items[i]) {
            while (i) { --i; free(p->items[i]); p->items[i] = NULL; }
            return 7;
        }
    }
    p->bytes = r->bytes;
    memcpy(r->items, p->items, sizeof(void *) * r->count);
    return 0;
}

static int release_raw(void *handle, uint32_t type) {
    driver *d = handle;
    if (!d || (type && type != 5)) return 5;
    pool *p = &d->raw[type != 0];
    if (!p->items[0]) return 5;
    if (type == 5)
        for (event *e = d->events; e; e = e->next) if (e->job && e->uses_output) return 5;
    for (unsigned i = 0; i < XE_LIMIT; i++) free(p->items[i]);
    *p = (pool){0};
    return 0;
}

static int import_texture(void *handle, xe_texture *r) {
    driver *d = handle;
    if (!d || !r || !r->type || r->type > 27 || d->textures[r->type]) return 5;
    IOSurfaceRef s = r->surface;
    if (!s || CFGetTypeID(s) != IOSurfaceGetTypeID()) return 5;
    size_t scale = IOSurfaceGetPixelFormat(s) == XE_P010 ? 2 : 1;
    if ((scale == 1 && IOSurfaceGetPixelFormat(s) != 0x34323076) || IOSurfaceGetPlaneCount(s) != 2 ||
        IOSurfaceGetAllocSize(s) != (scale == 2 ? XE_P010_BYTES : XE_BYTES) || IOSurfaceGetWidth(s) != 64 ||
        IOSurfaceGetHeight(s) != 64) return 5;
    uint8_t *base = IOSurfaceGetBaseAddress(s);
    if (!base || ((uintptr_t)base & 4095)) return 5;
    for (unsigned i = 0; i < 2; i++)
        if (IOSurfaceGetBaseAddressOfPlane(s, i) != base + i * 4096 * scale ||
            IOSurfaceGetBytesPerRowOfPlane(s, i) != 64 * scale ||
            IOSurfaceGetWidthOfPlane(s, i) != (64u >> i) ||
            IOSurfaceGetHeightOfPlane(s, i) != (64u >> i) ||
            IOSurfaceGetBytesPerElementOfPlane(s, i) != (scale << i)) return 5;
    CFRetain(s);
    d->textures[r->type] = s;
    return 0;
}

static int release_texture(void *handle, uint32_t type) {
    driver *d = handle;
    if (!d || !type || type > 27 || !d->textures[type]) return 5;
    CFRelease(d->textures[type]);
    d->textures[type] = NULL;
    return 0;
}

static int init(context *c, const avd_context_prefix *p) {
    if (!p || !p->width || !p->height || p->width > 7680 || p->height > 4320) return 5;
    if (p->kind == 0x20) {
        if (p->variant != 0x40 && p->variant != 0x80 && p->variant != XE_HEVC_ENCODE) return 4;
        c->value = 26;
        c->desc = *p;
        return 0;
    }
    // Private layout probes. Never advertise these as observed Apple routes.
    if (p->kind == 1 && (p->variant == XE_AV1_LAYOUT || p->variant == XE_VEBOX_LAYOUT)) {
        if (c->owner->device || p->width != 64 || p->height != 64) return 4;
        c->desc = *p;
        return 0;
    }
    for (unsigned i = 0; i < supported.count; i++) {
        if (p->kind && p->kind == supported.routes[i].kind && p->variant == supported.routes[i].variant) {
            c->desc = *p;
            return 0;
        }
    }
    return 4;
}

static int execute(context *c, const avd_command *cmd, void **out) {
    driver *d = c->owner;
    xe_transfer *t = cmd->payload;
    event *e = calloc(1, sizeof(*e));
    if (!e) return 7;
    e->source = lookup(d, t->engine);
    if (d->device) {
        e->uses_output = c->desc.kind == 0x20;
        e->job = xe_submit(d->device, t->engine == XE_VEBOX, t->surface,
                           e->uses_output ? d->raw[1].items[0] : NULL);
        if (!e->job) { free(e); return 1; }
    } else if (c->desc.kind == 0x20) {
        pak_codec codec = c->desc.variant != XE_HEVC_ENCODE ? PAK_AVC :
            IOSurfaceGetPixelFormat(t->surface) == XE_P010 ? PAK_MAIN10 : PAK_MAIN;
        c->words = encode_pak(c->offline, MFX_SHORT_WORDS, codec,
                              c->desc.width, c->desc.height, c->value);
        if (!c->words) { free(e); return 5; }
    } else if (c->desc.kind == 1) {
        // Synthetic CPU-only fragments. Never exposed to the live transport.
        const unsigned depth = IOSurfaceGetPixelFormat(t->surface) == XE_P010 ? 10 : 8;
        if (c->desc.variant == XE_AV1_LAYOUT)
            c->words = av1_avp(c->offline, MFX_SHORT_WORDS, 1ull << 32, depth);
        else if (c->desc.variant == XE_VEBOX_LAYOUT)
            c->words = vebox(c->offline, MFX_SHORT_WORDS, 1ull << 32, depth == 10 ? VE_P010 : VE_NV12, false);
        else c->words = c->desc.variant == 0x200 ?
            mfx_picture(c->offline, MFX_LONG_WORDS, 1, 0) :
            hevc_hcp(c->offline, MFX_LONG_WORDS, (hcp_picture){
                1ull << 32, depth, depth == 10 ? MAIN10_BYTES : MAIN_BYTES});
        if (!c->words) { free(e); return 5; }
    }
    e->source->sequence++;
    CFRetain(t->surface);
    e->surface = t->surface;
    e->status = 2;
    e->next = d->events;
    d->events = e;
    *out = e;
    return 0;
}
static const methods ops = {.init = init, .exec = execute};

static context **find(driver *d, void *token) {
    for (unsigned i = 0; i < XE_LIMIT; i++)
        if (d->contexts[i] == token) return &d->contexts[i];
    return NULL;
}

static int create_contexts(void *handle, void *args) {
    driver *d = handle;
    xe_init *a = args;
    if (!d || !a || !a->contexts || !a->descriptors) return 5;
    avd_pointer_list *l = a->descriptors;
    if (!l->items || !l->count || l->count > XE_LIMIT) return 5;
    context *tmp[XE_LIMIT] = {0};
    unsigned available = 0;
    for (unsigned i = 0; i < XE_LIMIT; i++) available += !d->contexts[i];
    if (available < l->count) return 7;
    for (unsigned i = 0; i < l->count; i++) {
        context *c = tmp[i] = calloc(1, sizeof(*c));
        int rc = 7;
        if (c) {
            c->ops = &ops;
            c->owner = d;
            rc = c->ops->init(c, l->items[i]);
        }
        if (rc) {
            for (unsigned j = 0; j <= i; j++) free(tmp[j]);
            return rc;
        }
    }
    for (unsigned i = 0; i < l->count; i++) {
        *find(d, NULL) = tmp[i];
        a->contexts[i] = tmp[i];
    }
    return 0;
}

static int delete_contexts(void *handle, avd_pointer_list *l) {
    driver *d = handle;
    if (!d || !l || !l->items || !l->count || l->count > XE_LIMIT) return 5;
    for (unsigned i = 0; i < l->count; i++) {
        if (!l->items[i] || !find(d, l->items[i])) return 4;
        for (unsigned j = 0; j < i; j++) if (l->items[i] == l->items[j]) return 5;
    }
    for (unsigned i = 0; i < l->count; i++) {
        context **slot = find(d, l->items[i]);
        free(*slot);
        *slot = NULL;
    }
    return 0;
}

// One event per head. Validate the entire chain before dispatching its first match.
static int schedule(void *handle, avd_pointer_list *l, avd_pointer_list *out) {
    driver *d = handle;
    if (!d || !l) return 5;
    if (!l->count) return 0;
    if (!out || !out->items || !l->items || l->count > XE_LIMIT || out->count < l->count) return 5;
    if (d->device) {
        if (l->count != 1) return 5;
        for (event *e = d->events; e; e = e->next) if (e->job) return 5;
    }
    avd_command *selected[XE_LIMIT] = {0};
    for (unsigned i = 0; i < l->count; i++) {
        unsigned depth = 0;
        for (avd_command *m = l->items[i]; m; m = m->next) {
            if (++depth > XE_LIMIT) return 5;
            context *c = m->context;
            if (!c || !find(d, c) || c->ops != &ops || c->owner != d ||
                m->kind != c->desc.kind || m->variant != c->desc.variant ||
                m->discriminator != XE_REPLAY) return 4;
            xe_transfer *t = m->payload;
            if (!t || t->magic != XE_REPLAY || !t->surface || !lookup(d, t->engine) ||
                (d->device && (t->engine == XE_RENDER || c->desc.width != 64 || c->desc.height != 64))) return 5;
            unsigned k = 1;
            while (k <= 27 && d->textures[k] != t->surface) k++;
            if (k > 27) return 5;
            if (c->desc.kind == 0x20) {
                if (t->engine != XE_MFX || c->desc.width != 64 || c->desc.height != 64) return 5;
                if (d->device) {
                    if (!d->raw[1].items[0] || d->raw[1].bytes < 4096) return 5;
                } else if (c->desc.variant != XE_HEVC_ENCODE &&
                           IOSurfaceGetPixelFormat(t->surface) == XE_P010) return 5;
            } else if (c->desc.variant == XE_AV1_LAYOUT || c->desc.variant == XE_VEBOX_LAYOUT) {
                if (t->engine != (c->desc.variant == XE_AV1_LAYOUT ? XE_MFX : XE_VEBOX)) return 5;
            } else if (IOSurfaceGetPixelFormat(t->surface) == XE_P010 &&
                (c->desc.kind != 1 || c->desc.variant != 0x800)) return 5;
            if (!d->device && c->desc.kind == 1) {
                unsigned side = c->desc.variant == 0x200 ? 16 : 64;
                if (c->desc.width != side || c->desc.height != side) return 5;
            }
            if (!selected[i]) selected[i] = m;
        }
        if (!selected[i]) return 4;
    }
    for (unsigned i = 0; i < l->count; i++) {
        context *c = selected[i]->context;
        if (c->ops->exec(c, selected[i], &out->items[i])) return 1;
    }
    return 0;
}

static int query(void *handle, avd_status_list *l) {
    driver *d = handle;
    if (!d || !l || l->count > XE_LIMIT || (l->count && !l->items)) return 5;
    int rc = 0;
    for (unsigned i = 0; i < l->count; i++) {
        avd_status_entry *s = &l->items[i];
        s->status = 3;
        engine *source = lookup(d, s->engine);
        if (!source) return 6;
        if (!s->event) { s->status = 1; continue; }
        event *e = d->events;
        while (e && e != s->event) e = e->next;
        if (!e || e->source != source) { rc = 5; continue; }
        if (e->status == 2) {
            e->status = e->job ? xe_poll(e->job, s->wait != 0) : (s->wait ? 1 : 2);
            if (e->status != 2) {
                if (e->job && !xe_finish(e->job)) e->status = 3;
                e->job = NULL;
                CFRelease(e->surface);
                e->surface = NULL;
            }
        }
        s->status = e->status;
    }
    return rc;
}

static int parameter(driver *d, xe_param *p, bool local, bool set) {
    if (!d || !p || local != !!p->context) return 5;
    uint32_t *value = &d->value;
    if (local) {
        context **slot = find(d, p->context);
        if (!slot || (*slot)->ops != &ops) return 4;
        if (!set && !d->device && p->key >= XE_WORD_COUNT) {
            context *c = *slot;
            if (p->key == XE_WORD_COUNT) p->value = (uint32_t)c->words;
            else if (p->key - XE_FIRST_WORD < c->words) p->value = c->offline[p->key - XE_FIRST_WORD];
            else return 5;
            return 0;
        }
        if (set && (*slot)->desc.kind == 0x20 && p->value > 51) return 5;
        value = &(*slot)->value;
    }
    if (p->key != 1) return 5;
    if (set) *value = p->value;
    else p->value = *value;
    return 0;
}
static int set_context(void *d, xe_param *p) { return parameter(d, p, true, true); }
static int get_context(void *d, xe_param *p) { return parameter(d, p, true, false); }
static int set_driver(void *d, xe_param *p) { return parameter(d, p, false, true); }
static int get_driver(void *d, xe_param *p) { return parameter(d, p, false, false); }

static int delete_driver(void *handle) {
    driver *d = handle;
    if (!d) return 5;
    driver **link = &d->parent->drivers;
    while (*link && *link != d) link = &(*link)->next;
    if (!*link) return 5;
    *link = d->next;
    while (d->events) {
        event *e = d->events;
        d->events = e->next;
        if (e->job) xe_finish(e->job);
        if (e->surface) CFRelease(e->surface);
        free(e);
    }
    if (d->device) xe_close(d->device);
    for (unsigned i = 1; i <= 27; i++) release_texture(d, i);
    release_raw(d, 0);
    release_raw(d, 5);
    for (unsigned i = 0; i < XE_LIMIT; i++) free(d->contexts[i]);
    free(d);
    return 0;
}

int32_t AVD_CreateAVDAccelerator(avd_table **out, const avd_input *in, avd_info *info) {
    if (!out) return 5;
    *out = NULL;
    if (!in || !info || !in->mask || !in->services) return 5;
    uint32_t magic;
    memcpy(&magic, in->reserved0, sizeof magic);
    if (magic != XE_REPLAY) return 5;
    state *s = calloc(1, sizeof(*s));
    avd_table *a = calloc(1, sizeof(*a));
    if (!a || !s) { free(s); free(a); return 7; }
    s->input = *in;
    for (unsigned i = 0; i < 32; i++)
        if (in->mask & (1u << i)) s->services[i] = in->services[i];
    s->input.services = s->services;
    s->caps = supported;
    *a = (avd_table){
        s, create_driver, (uintptr_t)delete_driver, create_contexts, (uintptr_t)delete_contexts,
        0, (uintptr_t)allocate_raw, (uintptr_t)release_raw, 0,
        (uintptr_t)import_texture, (uintptr_t)release_texture, schedule, query,
        (uintptr_t)set_context, (uintptr_t)get_context, (uintptr_t)set_driver, (uintptr_t)get_driver
    };
    *info = (avd_info){.renderer = 0x7d55, .capabilities = &s->caps, .name_prefix = "XeVADriver"};
    const uint32_t fields[] = {4, 9, 0};
    memcpy(info->reserved10, fields, sizeof fields);
    *out = a;
    return 0;
}

int32_t AVD_DestroyAVDAccelerator(avd_table *a) {
    if (!a || !a->private_data) return 5;
    state *s = a->private_data;
    while (s->drivers) delete_driver(s->drivers);
    free(s);
    free(a);
    return 0;
}
