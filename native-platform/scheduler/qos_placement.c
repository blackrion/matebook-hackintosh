// SPDX-License-Identifier: MIT
// Independent wake-up samples. CPUID is outside the timed interval.
#include <cpuid.h>
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdint.h>

enum { N = 128 };
typedef struct {
    qos_class_t qos;
    unsigned type[N], apic[N];
    uint64_t late[N];
    int complete;
} samples;

static unsigned cpu(unsigned leaf, unsigned *id) {
    unsigned a, b, c, d;
    __cpuid_count(leaf, 0, a, b, c, d);
    *id = b >> 24;
    return a >> 24;
}

static void *measure(void *arg) {
    samples *s = arg;
    mach_timebase_info_data_t tb;
    if (pthread_set_qos_class_self_np(s->qos, 0) ||
        qos_class_self() != s->qos || mach_timebase_info(&tb) != KERN_SUCCESS)
        return NULL;
    unsigned max = __get_cpuid_max(0, NULL);
    for (unsigned i = 0; i < N; ++i) {
        uint64_t due = mach_absolute_time() + 1000000ull * tb.denom / tb.numer;
        if (mach_wait_until(due) != KERN_SUCCESS) return NULL;
        uint64_t now = mach_absolute_time();
        if (now < due) return NULL;
        s->late[i] = (now - due) * tb.numer / tb.denom;
        unsigned before, after, unused;
        cpu(1, &before);
        unsigned type = max >= 0x1a ? cpu(0x1a, &unused) : 0;
        cpu(1, &after);
        s->type[i] = before == after ? type : 0;
        s->apic[i] = after;
    }
    s->complete = 1;
    return NULL;
}

int main(void) {
    static samples rows[] = {{.qos=QOS_CLASS_USER_INTERACTIVE}, {.qos=QOS_CLASS_BACKGROUND}};
    pthread_t threads[2];
    for (unsigned i = 0; i < 2; ++i)
        if (pthread_create(&threads[i], NULL, measure, &rows[i])) return 1;
    for (unsigned i = 0; i < 2; ++i) {
        samples *s = &rows[i];
        if (pthread_join(threads[i], NULL) || !s->complete) return 1;
        for (unsigned j = 0; j < N; ++j)
            printf("%s %llu %u %u\n", i ? "background" : "interactive",
                   (unsigned long long)s->late[j], s->type[j], s->apic[j]);
    }
}
