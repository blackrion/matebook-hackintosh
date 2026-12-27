#include <fcntl.h>
#include <libproc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void record(const char *event) {
    const char *file = getenv("VT_DISCOVERY_LOG");
    if (!file || !*file) file = "/tmp/vt-discovery-probe.jsonl";
    char path[PROC_PIDPATHINFO_MAXSIZE] = {0}, escaped[6 * sizeof(path)];
    proc_pidpath(getpid(), path, sizeof(path));
    char *p = escaped;
    for (const unsigned char *s = (unsigned char *)path; *s; ++s) {
        if (*s < 32 || *s == '"' || *s == '\\')
            p += sprintf(p, "\\u%04x", *s);
        else *p++ = *s;
    }
    *p = 0;
    char line[sizeof(escaped) + 256];
    int n = snprintf(line, sizeof(line),
        "{\"event\":\"%s\",\"pid\":%d,\"uid\":%u,\"process_path\":\"%s\",\"timestamp_ms\":%llu}\n",
        event, getpid(), getuid(), escaped, clock_gettime_nsec_np(CLOCK_REALTIME) / 1000000ULL);
    int fd = open(file, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
        st.st_nlink == 1 && n > 0 && (size_t)n < sizeof(line))
        (void)write(fd, line, n);
    close(fd);
}

__attribute__((constructor)) static void loaded(void) { record("ctor"); }

// Fail before touching any private codec arguments or publishing an instance.
int32_t XeDecoderCreate(void) { record("decoder_factory"); return -19901; }
int32_t XeEncoderCreate(void) { record("encoder_factory"); return -19902; }
