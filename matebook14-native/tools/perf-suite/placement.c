#if defined(__x86_64__)
#include <cpuid.h>
#include <mach/mach.h>
#include <stdatomic.h>
#endif
#include <string.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static int req[2], ack[2];

#if defined(__x86_64__)
typedef struct {
  int samples;
  int p_hits;
  atomic_bool done;
  qos_class_t reported;
  thread_extended_info_data_t info;
} probe_arg_t;
#endif

static void *worker(void *ctx) {
  (void)ctx;
  char c;
  while (read(req[0], &c, 1) == 1)
    if (write(ack[1], &c, 1) != 1)
      exit(2);
  return NULL;
}

#if defined(__x86_64__)
static void *probe_thread(void *ctx) {
  probe_arg_t *arg = (probe_arg_t *)ctx;
  volatile uint64_t acc = 0;
  int p = 0;
  for (int i = 0; i < arg->samples; i++) {
    for (int k = 0; k < 4000; k++)
      acc += (uint64_t)(k ^ i);
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(0x1a, 0, a, b, c, d);
    unsigned kind = a >> 24;
    if (i == arg->samples / 2) {
      mach_msg_type_number_t count = THREAD_EXTENDED_INFO_COUNT;
      if (pthread_get_qos_class_np(pthread_self(), &arg->reported, NULL) ||
          thread_info(pthread_mach_thread_np(pthread_self()), THREAD_EXTENDED_INFO,
                      (thread_info_t)&arg->info, &count) != KERN_SUCCESS)
        exit(2);
    }
    if (kind == 0x40)
      p++;
    else if (kind != 0x20)
      exit(3);
    if ((i & 7) == 7)
      usleep(100);
  }
  if (acc == 0xdeadbeefULL)
    fprintf(stderr, ".");
  arg->p_hits = p;
  atomic_store(&arg->done, 1);
  return NULL;
}

static int measure_isolated(const char *name, qos_class_t qos, int samples) {
  pthread_attr_t attr;
  pthread_t th;
  probe_arg_t arg = {.samples = samples, .done = 0};
  if (pthread_attr_init(&attr))
    exit(2);
  if (pthread_attr_set_qos_class_np(&attr, qos, 0))
    exit(2);
  if (pthread_create(&th, &attr, probe_thread, &arg))
    exit(2);
  pthread_attr_destroy(&attr);
  // Joining a running worker donates the waiter's priority on Darwin.
  while (!atomic_load(&arg.done))
    usleep(1000);
  if (pthread_join(th, NULL))
    exit(2);
  printf("\"%s_qos\":{\"requested\":%u,\"reported\":%u,"
         "\"pth_priority\":%d,\"pth_curpri\":%d},",
         name, qos, arg.reported, arg.info.pth_priority, arg.info.pth_curpri);
  return arg.p_hits;
}
#endif

int main(int argc, char **argv) {
  int ipc_only = argc == 2 && !strcmp(argv[1], "--ipc");
  int n = ipc_only ? 3000 : (argc == 2 ? atoi(argv[1]) : 1000);
  if (n <= 0 || n > 50000)
    return 2;
  if (!ipc_only) {
#if defined(__x86_64__)
    printf("{");
    int ui = measure_isolated("ui", QOS_CLASS_USER_INTERACTIVE, n);
    int bg = measure_isolated("bg", QOS_CLASS_BACKGROUND, n);
    int utility = measure_isolated("utility", QOS_CLASS_UTILITY, n);
    printf("\"utility_p\":%d,\"utility_e\":%d,\"ui_e\":%d,\"bg_e\":%d,",
           utility, n - utility, n - ui, n - bg);
    printf("\"ui_p\":%d,\"bg_p\":%d,", ui, bg);
#else
    return 3; // Intel core placement is unavailable on this architecture.
#endif
  } else {
    printf("{");
  }

  pthread_attr_t attr;
  pthread_t thread;
  if (pthread_attr_init(&attr) ||
      pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE, 0))
    return 2;
  if (pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0))
    return 2;
  if (pipe(req) || pipe(ack) || pthread_create(&thread, &attr, worker, NULL))
    return 2;
  pthread_attr_destroy(&attr);

  printf("\"samples_each\":%d,\"rtt_ns\":[", n);
  for (int i = 0; i < n; i++) {
    char c = 1;
    uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    if (write(req[1], &c, 1) != 1 || read(ack[0], &c, 1) != 1)
      return 2;
    uint64_t dt = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start;
    printf("%s%llu", i ? "," : "", (unsigned long long)dt);
  }
  close(req[1]);
  pthread_join(thread, NULL);
  close(req[0]);
  close(ack[0]);
  close(ack[1]);
  puts("]}");
  return 0;
}
