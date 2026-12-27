// SPDX-License-Identifier: MIT
// Measure the /tmp filesystem and user-space wakeups. No affinity or policy changes.
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

enum { MiB = 1 << 20, blocks = 12, samples = 128, rounds = 4096 };
static unsigned char buffer[MiB] __attribute__((aligned(4096)));

static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW); }

static int compare(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void latency(uint64_t *ns) {
    qsort(ns, samples, sizeof(*ns), compare);
    printf("\"p50_us\":%.3f,\"p95_us\":%.3f", ns[samples/2-1]/1e3, ns[(samples*95-1)/100]/1e3);
}

static void storage(void) {
    char path[] = "/tmp/flmh-response.XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0 || unlink(path) || fcntl(fd, F_NOCACHE, 1)) {
        perror("temporary F_NOCACHE file");
        exit(1);
    }
    arc4random_buf(buffer, MiB);
    uint64_t t = now();
    for (int i = 0; i < blocks; ++i)
        if (write(fd, buffer, MiB) != MiB) exit(1);
    if (fsync(fd)) exit(1);
    double write_rate = blocks * 1e9 / (now()-t);
    t = now();
    for (int i = 0; i < blocks; ++i)
        if (pread(fd, buffer, MiB, i*MiB) != MiB) exit(1);
    double read_rate = blocks * 1e9 / (now()-t);
    uint64_t ns[samples];
    for (int i = 0; i < samples; ++i) {
        off_t offset = 4096 * arc4random_uniform(blocks*MiB/4096);
        t = now();
        if (pread(fd, buffer, 4096, offset) != 4096) exit(1);
        ns[i] = now()-t;
    }
    if (close(fd)) exit(1);
    printf("{\"storage\":{\"write_mib_s\":%.2f,\"read_mib_s\":%.2f,", write_rate, read_rate);
    latency(ns);
    printf("}");
}

struct trial {
    qos_class_t qos;
    dispatch_semaphore_t request, reply;
    uint64_t ns[samples];
};

static void *worker(void *arg) {
    struct trial *t = arg;
    if (pthread_set_qos_class_self_np(t->qos, 0) || qos_class_self() != t->qos) exit(1);
    const struct timespec delay = {0, 1000000};
    for (int i = 0; i < samples; ++i) {
        uint64_t start = now();
        if (nanosleep(&delay, NULL)) exit(1);
        uint64_t elapsed = now()-start;
        t->ns[i] = elapsed > 1000000 ? elapsed-1000000 : 0;
    }
    dispatch_semaphore_signal(t->reply);
    for (int i = 0; i < rounds; ++i) {
        dispatch_semaphore_wait(t->request, DISPATCH_TIME_FOREVER);
        dispatch_semaphore_signal(t->reply);
    }
    return NULL;
}

static void measure(qos_class_t qos, const char *name) {
    struct trial t = {.qos=qos, .request=dispatch_semaphore_create(0), .reply=dispatch_semaphore_create(0)};
    pthread_t thread;
    if (!t.request || !t.reply || pthread_create(&thread, NULL, worker, &t)) exit(1);
    dispatch_semaphore_wait(t.reply, DISPATCH_TIME_FOREVER);
    uint64_t start = now();
    for (int i = 0; i < rounds; ++i) {
        dispatch_semaphore_signal(t.request);
        dispatch_semaphore_wait(t.reply, DISPATCH_TIME_FOREVER);
    }
    double rate = rounds * 1e9 / (now()-start);
    if (pthread_join(thread, NULL)) exit(1);
    dispatch_release(t.request);
    dispatch_release(t.reply);
    printf(",\"%s\":{\"roundtrips_s\":%.2f,", name, rate);
    latency(t.ns);
    printf("}");
}

int main(void) {
    storage();
    measure(QOS_CLASS_USER_INTERACTIVE, "interactive");
    measure(QOS_CLASS_BACKGROUND, "background");
    puts("}");
    return 0;
}
