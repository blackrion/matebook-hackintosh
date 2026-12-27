// SPDX-License-Identifier: MIT
#ifndef AVD_ABI_25G342_H
#define AVD_ABI_25G342_H
#include <stddef.h>
#include <stdint.h>

// Darwin x86_64 only. Local names describe observed access, not Apple typedefs.
typedef struct {
    uint8_t reserved0[8];
    const uint32_t *services;
    uint32_t mask;
    uint8_t reserved14[0x14];
} avd_input;

typedef struct {
    uint32_t renderer;
    uint8_t reserved04[4];
    void *capabilities;
    uint8_t reserved10[0x0c];
    char name_prefix[16]; // ICL stores 16 bytes. Not necessarily terminated.
    uint8_t reserved2c[0xfc];
} avd_info;

typedef struct avd_table avd_table;
typedef struct {
    uint32_t selector;
    uint8_t reserved04[4];
    avd_table *accelerator;
} avd_driver_create;

typedef struct {
    uint32_t kind;
    uint8_t reserved04[4];
    uint64_t variant;
    uint8_t reserved10[0x10];
    uint32_t width, height;
} avd_context_prefix; // Never use sizeof(prefix) as the descriptor stride.

typedef struct {
    uint32_t count;
    uint8_t reserved04[4];
    void **items;
} avd_pointer_list;

typedef struct avd_command {
    uint32_t kind;
    uint8_t reserved04[4];
    uint64_t variant;
    uint32_t discriminator;
    uint8_t reserved14[4];
    void *context;
    void *payload;
    uint8_t reserved28[8];
    struct avd_command *next;
} avd_command;

typedef struct {
    uint8_t reserved0[0x10];
    void *decoded_surface;
} avd_hevc_payload_prefix;

typedef struct {
    void *event;
    uint32_t engine, wait, status;
    uint8_t reserved14[4];
} avd_status_entry;

typedef struct {
    uint32_t count;
    uint8_t reserved04[4];
    avd_status_entry *items;
} avd_status_list;

// Unverified prototypes are address slots only, never callable through this view.
struct avd_table {
    void *private_data;
    int32_t (*create_driver)(void **, avd_driver_create *);
    uintptr_t delete_driver;
    int32_t (*create_contexts)(void *, void *);
    uintptr_t delete_contexts;
    uintptr_t reserved28;
    uintptr_t allocate_raw;
    uintptr_t release_raw;
    uintptr_t reserved40;
    uintptr_t allocate_resources;
    uintptr_t release_resources;
    int32_t (*schedule)(void *, avd_pointer_list *, avd_pointer_list *);
    int32_t (*query_status)(void *, avd_status_list *);
    uintptr_t set_context, get_context, set_driver, get_driver;
};

#define AVD_OFFSET(T, F, O) _Static_assert(offsetof(T, F) == (O), #T "." #F)
_Static_assert(sizeof(void *) == 8, "LP64 required");
_Static_assert(sizeof(avd_input) == 0x28, "ICL copy extent");
_Static_assert(sizeof(avd_info) == 0x128, "GVA info extent");
_Static_assert(sizeof(avd_table) == 0x88, "ICL table");
_Static_assert(sizeof(avd_status_entry) == 0x18, "status stride");
AVD_OFFSET(avd_command, variant, 8);
AVD_OFFSET(avd_command, discriminator, 0x10);
AVD_OFFSET(avd_command, context, 0x18);
AVD_OFFSET(avd_command, payload, 0x20);
AVD_OFFSET(avd_command, next, 0x30);
AVD_OFFSET(avd_hevc_payload_prefix, decoded_surface, 0x10);
AVD_OFFSET(avd_input, services, 8);
AVD_OFFSET(avd_input, mask, 0x10);
AVD_OFFSET(avd_info, renderer, 0);
AVD_OFFSET(avd_info, capabilities, 8);
AVD_OFFSET(avd_info, name_prefix, 0x1c);
AVD_OFFSET(avd_driver_create, accelerator, 8);
AVD_OFFSET(avd_context_prefix, variant, 8);
AVD_OFFSET(avd_context_prefix, width, 0x20);
AVD_OFFSET(avd_context_prefix, height, 0x24);
AVD_OFFSET(avd_pointer_list, items, 8);
AVD_OFFSET(avd_status_list, items, 8);
AVD_OFFSET(avd_status_entry, engine, 8);
AVD_OFFSET(avd_status_entry, wait, 0xc);
AVD_OFFSET(avd_status_entry, status, 0x10);
AVD_OFFSET(avd_table, private_data, 0);
AVD_OFFSET(avd_table, create_driver, 8);
AVD_OFFSET(avd_table, delete_driver, 0x10);
AVD_OFFSET(avd_table, create_contexts, 0x18);
AVD_OFFSET(avd_table, delete_contexts, 0x20);
AVD_OFFSET(avd_table, reserved28, 0x28);
AVD_OFFSET(avd_table, allocate_raw, 0x30);
AVD_OFFSET(avd_table, release_raw, 0x38);
AVD_OFFSET(avd_table, reserved40, 0x40);
AVD_OFFSET(avd_table, allocate_resources, 0x48);
AVD_OFFSET(avd_table, release_resources, 0x50);
AVD_OFFSET(avd_table, schedule, 0x58);
AVD_OFFSET(avd_table, query_status, 0x60);
AVD_OFFSET(avd_table, set_context, 0x68);
AVD_OFFSET(avd_table, get_context, 0x70);
AVD_OFFSET(avd_table, set_driver, 0x78);
AVD_OFFSET(avd_table, get_driver, 0x80);
#undef AVD_OFFSET

int32_t AVD_CreateAVDAccelerator(avd_table **, const avd_input *, avd_info *);
int32_t AVD_DestroyAVDAccelerator(avd_table *);
#endif
