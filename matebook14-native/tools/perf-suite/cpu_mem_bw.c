#include <dispatch/dispatch.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
static int cmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}
int main(int argc, char **argv) {
  int mb = 128, iters = 4, reps = 5, dram = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--quick")) {
      mb = 16;
      iters = 2;
      reps = 3;
    } else if (!strcmp(argv[i], "--dram")) {
      dram = 1;
    } else if (strcmp(argv[i], "--json") &&
               sscanf(argv[i], "--mb=%d", &mb) != 1 &&
               sscanf(argv[i], "--iters=%d", &iters) != 1 &&
               sscanf(argv[i], "--reps=%d", &reps) != 1)
      return 2;
  }
  if (mb < 1 || mb > 1024 || iters < 1 || iters > 100 || reps < 1 || reps > 99)
    return 2;
  uint64_t l3_bytes = 0;
  size_t l3_len = sizeof(l3_bytes);
  if (sysctlbyname("hw.l3cachesize", &l3_bytes, &l3_len, NULL, 0) != 0)
    l3_bytes = 0;
  if (dram) {
    int min_mb = 128;
    if (l3_bytes > 0) {
      uint64_t four_l3_mib = (4 * l3_bytes + 1048575ULL) / 1048576ULL;
      if (four_l3_mib > (uint64_t)min_mb && four_l3_mib <= 1024)
        min_mb = (int)four_l3_mib;
    }
    if (mb < min_mb)
      mb = min_mb;
  }
  size_t n = (size_t)mb * 262144, t = sysconf(_SC_NPROCESSORS_ONLN);
  float *a = malloc(n * 4), *b = malloc(n * 4), *c = malloc(n * 4),
        *s = calloc(t, sizeof(float));
  if (!a || !b || !c || !s)
    return 2;
  for (size_t i = 0; i < n; i++) {
    a[i] = i % 23;
    b[i] = 2;
    c[i] = 0;
  }
  printf("{\"threads\":%zu,\"MiB_per_array\":%d", t, mb);
  if (l3_bytes > 0) {
    int exceeds_l3 = (uint64_t)mb * 1048576ULL > l3_bytes;
    printf(",\"l3_MiB\":%.2f,\"exceeds_l3\":%s",
           (double)l3_bytes / 1048576.0, exceeds_l3 ? "true" : "false");
  } else {
    printf(",\"l3_MiB\":null,\"exceeds_l3\":null");
  }
  for (int k = 0; k < 4; k++) {
    double rate[99];
    for (int r = 0; r < reps; r++) {
      uint64_t start = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
      for (int j = 0; j < iters; j++)
        dispatch_apply(t, DISPATCH_APPLY_AUTO, ^(size_t q) {
          size_t l = q * n / t, h = (q + 1) * n / t;
          switch (k) {
          case 0: {
            float sum = 0;
#pragma clang loop vectorize(enable)
            for (size_t i = l; i < h; i++)
              sum += a[i];
            s[q] = sum;
            break;
          }
          case 1:
            for (size_t i = l; i < h; i++)
              c[i] = j + 1;
            break;
          case 2:
            memcpy(c + l, a + l, 4 * (h - l));
            break;
          case 3:
            for (size_t i = l; i < h; i++)
              c[i] = a[i] + 3 * b[i];
            break;
          }
        });
      rate[r] = 4. * n * iters * (k < 2 ? 1 : k) /
                (clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - start);
    }
    if (!s[0] ||
        (k && c[n - 1] != (k == 1 ? iters : a[n - 1] + (k == 3 ? 6 : 0))))
      return 1;
    qsort(rate, reps, sizeof(double), cmp);
    printf(",\"%s_GBs\":%.3f",
           ((char *[]){"read", "write", "copy", "triad"})[k],
           (rate[(reps - 1) / 2] + rate[reps / 2]) / 2);
  }
  puts("}");
  free(a);
  free(b);
  free(c);
  free(s);
}
