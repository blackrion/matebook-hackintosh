// SPDX-License-Identifier: MIT
// Discovery only. No transport, replay ABI, or codec routes in this image.
#include "avd_abi_25g342.h"
#include "presentation.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

typedef struct instance {
    avd_table table;
    xe_presentation presentation;
    struct instance *next;
    // Zero engines and zero routes. The remaining capability layout is unknown.
    uint32_t empty_caps[5];
} instance;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static instance *active;

static int32_t reject_driver(void **out, avd_driver_create *args) {
    if (!out) return 5;
    *out = NULL;
    if (!args || args->selector >= 32 || !args->accelerator) return 5;
    return 4; // No verified service binding.
}

static int32_t reject_contexts(void *driver, void *args) {
    (void)driver; (void)args;
    return 5;
}

static int32_t reject_schedule(void *driver, avd_pointer_list *in, avd_pointer_list *out) {
    (void)driver; (void)in; (void)out;
    return 5;
}

static int32_t reject_query(void *driver, avd_status_list *list) {
    (void)driver; (void)list;
    return 5;
}

int32_t AVD_CreateAVDAccelerator(avd_table **out, const avd_input *in, avd_info *info) {
    if (!out) return 5;
    *out = NULL;
    if (!info) return 5;
    memset(info, 0, sizeof *info);
    // Only the ordinary zero-reserved discovery input has been qualified.
    // Service array extent and port ownership are unknown. Never read or retain it.
    const avd_input zero = {0};
    if (!in || !in->services || !in->mask ||
        memcmp(in->reserved0, zero.reserved0, sizeof in->reserved0) ||
        memcmp(in->reserved14, zero.reserved14, sizeof in->reserved14)) return 5;
    instance *s = calloc(1, sizeof *s);
    if (!s) return 7;
    s->presentation = xe_avd_presentation;
    s->table = (avd_table){.private_data=&s->presentation, .create_driver=reject_driver,
        .create_contexts=reject_contexts, .schedule=reject_schedule, .query_status=reject_query};
    info->renderer = 0x01080001;
    info->capabilities = s->empty_caps;
    memcpy(info->name_prefix, "XeVADriver", sizeof "XeVADriver");
    pthread_mutex_lock(&lock);
    s->next = active;
    active = s;
    pthread_mutex_unlock(&lock);
    *out = &s->table;
    return 0;
}

int32_t AVD_DestroyAVDAccelerator(avd_table *table) {
    // Compare addresses under lock, never dereference a caller-supplied table.
    pthread_mutex_lock(&lock);
    instance **link = &active;
    while (*link && &(*link)->table != table) link = &(*link)->next;
    instance *s = *link;
    if (s) *link = s->next;
    pthread_mutex_unlock(&lock);
    if (!s) return 5;
    free(s);
    return 0;
}
