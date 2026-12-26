#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// A notification is only a trigger. The opt-in must be a private regular
// file belonging to root, and is never opened for either reading or writing.
static inline int pt_marker_allowed(const struct stat *st) {
    return st && S_ISREG(st->st_mode) && st->st_uid == 0 && st->st_nlink == 1 &&
           !(st->st_mode & (S_IWGRP | S_IWOTH));
}

/* One observation per completed CB. Only the first five fields partition wall
 * time. All other durations are nested observations or independent clocks. */
enum { PT_QUEUE, PT_PREP, PT_FENCE, PT_MARK, PT_FINISH, PT_TOTAL, PT_LOCK,
       PT_GPU, PT_LAG, PT_FIRST, PT_LAST, PT_CAPTURE, PT_METRICS };
enum { PT_METAL, PT_FOLD, PT_P4, PT_UMA, PT_IN, PT_KINDS };
#define PT_WINDOW 240
static const char *const pt_names[] = {"commit_to_submit_us", "copy_prep_us", "submit_to_fence_us",
    "fence_to_mark_us", "mark_to_finish_us", "commit_to_done_us", "ws_lock_wait_us", "gpu_hw_us",
    "fence_wakeup_lag_us", "first_submit_us", "last_submit_us", "capture_cb_us"};
static const char *const pt_kinds[] = {"metal_explicit", "folded_surface_out", "folded_p4", "uma_snapshot", "buffer_sync_in"};
typedef struct { uint64_t count, bytes; } pt_copy;
typedef struct {
    uint64_t ns[PT_METRICS], start, cursor;
    pt_copy copies[PT_KINDS];
    unsigned parts, surface, capture, ahead, worker, skipped, timed, calibrated, trace_parts;
} pt_sample;
typedef struct {
    uint64_t ns[PT_METRICS][PT_WINDOW], sum[PT_METRICS];
    unsigned n[PT_METRICS], count, surface, multi, parts, max_parts, capture, ahead, worker, skipped, trace_parts;
    pt_copy copies[PT_KINDS];
} pt_batch;
static inline void pt_copy_add(pt_sample *s, unsigned kind, uint64_t count, uint64_t bytes) {
    s->copies[kind].count += count;
    s->copies[kind].bytes += bytes;
}
static inline uint64_t pt_delta(uint64_t a, uint64_t b) { return b > a ? b-a : 0; }
/* Ahead submissions can overlap earlier parts. Charge only the portion after
 * the previous publication. Preserve the raw offsets for overlap analysis. */
static inline void pt_part(pt_sample *s, int ahead, uint64_t prep, uint64_t submit, uint64_t fence, uint64_t mark) {
    if (!submit || submit < s->start || fence < submit || mark < fence) return;
    if (!(s->ahead + s->worker)) s->ns[PT_FIRST] = submit - s->start;
    s->ns[PT_LAST] = submit - s->start;
    if (ahead) ++s->ahead; else ++s->worker;
    uint64_t cursor = s->cursor ? s->cursor : s->start;
    uint64_t wait = pt_delta(cursor, submit);
    if (prep > wait) prep = wait;
    s->ns[PT_QUEUE] += wait - prep;
    s->ns[PT_PREP] += prep;
    s->ns[PT_FENCE] += pt_delta(cursor > submit ? cursor : submit, fence);
    s->ns[PT_MARK] += pt_delta(cursor > fence ? cursor : fence, mark);
    if (mark > cursor) s->cursor = mark;
}
/* Empty submission parts skipped by nvmtl_skip_empty_on() never call vkQueueSubmit;
 * charge their commit->worker wait to PT_QUEUE/PT_PREP and advance cursor. */
static inline void pt_skip_part(pt_sample *s, uint64_t prep, uint64_t at) {
    if (!s || !at || at < s->start) return;
    ++s->skipped;
    uint64_t cursor = s->cursor ? s->cursor : s->start;
    uint64_t wait = pt_delta(cursor, at);
    if (prep > wait) prep = wait;
    s->ns[PT_QUEUE] += wait - prep;
    s->ns[PT_PREP] += prep;
    if (at > cursor) s->cursor = at;
}
static inline void pt_add(pt_batch *b, pt_sample s, uint64_t done) {
    if (b->count >= PT_WINDOW || done <= s.start) return;
    s.ns[PT_TOTAL] = done - s.start;
    if (s.cursor) s.ns[PT_FINISH] += pt_delta(s.cursor, done);
    s.ns[PT_CAPTURE] = s.ns[PT_TOTAL];
    unsigned submitted = s.ahead + s.worker;
    for (unsigned i=0; i<PT_METRICS; ++i) {
        if ((i == PT_GPU && (!submitted || s.timed != submitted)) ||
            (i == PT_LAG && (!submitted || s.calibrated != submitted)) ||
            (i == PT_CAPTURE && !s.capture) || ((i == PT_FIRST || i == PT_LAST) && !submitted)) continue;
        b->ns[i][b->n[i]++] = s.ns[i]; b->sum[i] += s.ns[i];
    }
    ++b->count; b->surface += !!s.surface; b->capture += !!s.capture;
    b->parts += s.parts; b->multi += s.parts > 1;
    if (s.parts > b->max_parts) b->max_parts = s.parts;
    b->ahead += s.ahead; b->worker += s.worker; b->skipped += s.skipped; b->trace_parts += s.trace_parts;
    for (unsigned i=0; i<PT_KINDS; ++i) {
        b->copies[i].count += s.copies[i].count; b->copies[i].bytes += s.copies[i].bytes;
    }
}
static inline double pt_pct(const pt_batch *b, uint64_t ns) {
    return b->sum[PT_TOTAL] ? 100.0 * ns / b->sum[PT_TOTAL] : 0;
}
static inline double pt_unknown(const pt_batch *b) {
    uint64_t known = 0;
    for (unsigned i=0; i<PT_TOTAL; ++i) known += b->sum[i];
    return 100.0 - pt_pct(b, known);
}
static inline int pt_compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}
static inline double pt_rank(const uint64_t *sorted, unsigned n, unsigned p) {
    return n ? sorted[(n*p+99)/100-1] / 1000.0 : 0;
}
/* Sort a detached window, never the live accumulator. */
static inline int pt_json(FILE *out, pt_batch *b) {
    fprintf(out, "{\"cb_count\":%u,\"surface_cb_count\":%u,\"multi_part_cbs\":%u,\"total_parts\":%u,"
        "\"max_parts_per_cb\":%u,\"capture_wait_cbs\":%u,\"ahead_parts\":%u,\"worker_parts\":%u,\"skipped_empty_parts\":%u,"
        "\"metal_trace_parts\":%u,\"metal_bytes_available\":false,\"unaccounted_pct\":%.9f,\"stages\":{",
        b->count,b->surface,b->multi,b->parts,b->max_parts,b->capture,b->ahead,b->worker,b->skipped,b->trace_parts,pt_unknown(b));
    for (unsigned i=0; i<PT_METRICS; ++i) {
        uint64_t *v = b->ns[i]; unsigned n = b->n[i];
        qsort(v,n,sizeof *v,pt_compare);
        fprintf(out, "%s\"%s\":{\"count\":%u,\"sum_ns\":%llu,\"mean\":%.6f,\"p50\":%.3f,\"p95\":%.3f,"
            "\"p99\":%.3f,\"max\":%.3f,\"pct\":%.6f}", i ? "," : "",pt_names[i],n,(unsigned long long)b->sum[i],
            n ? b->sum[i]/1000.0/n : 0,pt_rank(v,n,50),pt_rank(v,n,95),pt_rank(v,n,99),pt_rank(v,n,100),pt_pct(b,b->sum[i]));
    }
    fputs("},\"copy_kind\":{",out);
    for (unsigned i=0; i<PT_KINDS; ++i)
        fprintf(out,"%s\"%s\":{\"count\":%llu,\"copy_bytes\":%llu}",i ? "," : "",pt_kinds[i],
            (unsigned long long)b->copies[i].count,(unsigned long long)b->copies[i].bytes);
    fputs("}}\n",out);
    return ferror(out) ? -1 : 0;
}
