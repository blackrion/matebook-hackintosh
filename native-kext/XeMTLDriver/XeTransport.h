// SPDX-License-Identifier: MIT
#pragma once
#include "IOAccel.h"
#include "compiler/air_to_intel.h"
#include "compiler/air_render.h"

// Synchronous contract. Resources are retained by the caller until retirement.
typedef struct {
    void *pages;
    size_t length, offset;
} XeBinding;

typedef struct {
    bool (*available)(void);
    bool (*compute)(const nm_intel_cs_binary_t *, const XeBinding [3], unsigned groups);
    bool (*render)(const nm_render_program *, void *pixels, bool tile4, const void *texture, const void *vertex, const void *clip);
    kern_return_t (*handshake)(XeIdentity *);
    kern_return_t (*exchange)(const XePacket *);
} XeTransport;

extern const XeTransport XeOffline, XePrototype, XeIOAccelerator;
