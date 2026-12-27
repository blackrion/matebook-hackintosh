// Darwin-only LAN control for a Mac with two live adapters on the same subnet.
// Each endpoint is bound to an address owned by this machine. No host names,
// remote addresses, interface changes or public network service are involved.
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <errno.h>
#include <stddef.h>
#include <mach/mach_time.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

enum { Bytes = 1200, Batch = 4 };
typedef struct { uint64_t seq, sent; uint8_t payload[Bytes - 16]; } Datagram;
_Static_assert(sizeof(Datagram) == Bytes, "UDP payload");
typedef struct { int fd; unsigned index; struct sockaddr_in address; uint32_t mask; } Endpoint;
typedef struct { uint64_t tx, rx; } Counts;
typedef struct {
    int fd;
    uint64_t start, end, step, capacity, sent, missed_slots;
    uint8_t payload[Bytes - 16];
    int error;
} Stream;

static int local_endpoint(const char *name, Endpoint *ep) {
    if (strncmp(name, "en", 2) || !(ep->index = if_nametoindex(name))) return 0;
    struct ifaddrs *list;
    if (getifaddrs(&list)) return 0;
    for (struct ifaddrs *a = list; a; a = a->ifa_next) {
        if (!a->ifa_addr || !a->ifa_netmask || a->ifa_addr->sa_family != AF_INET ||
            !(a->ifa_flags & IFF_UP) || !(a->ifa_flags & IFF_RUNNING) || strcmp(a->ifa_name, name)) continue;
        uint32_t ip = ntohl(((struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr);
        if (ip >> 24 != 10 && ip >> 20 != 0xac1 && ip >> 16 != 0xc0a8) continue;
        ep->address = *(struct sockaddr_in *)a->ifa_addr;
        ep->mask = ((struct sockaddr_in *)a->ifa_netmask)->sin_addr.s_addr;
        break;
    }
    freeifaddrs(list);
    if (!ep->mask) return 0;
    ep->address.sin_port = 0;
    ep->fd = socket(AF_INET, SOCK_DGRAM, 0);
    socklen_t size = sizeof(ep->address);
    return ep->fd >= 0 &&
        !setsockopt(ep->fd, IPPROTO_IP, IP_BOUND_IF, &ep->index, sizeof(ep->index)) &&
        !bind(ep->fd, (struct sockaddr *)&ep->address, size) &&
        !getsockname(ep->fd, (struct sockaddr *)&ep->address, &size);
}

static int counts(unsigned index, Counts *out) {
    int req[] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, (int)index};
    uint8_t storage[65536] __attribute__((aligned(8)));
    size_t n = sizeof(storage);
    if (sysctl(req, 6, storage, &n, NULL, 0) || n < sizeof(struct if_msghdr2)) return 0;
    const struct if_msghdr2 *m = (const struct if_msghdr2 *)storage;
    if (m->ifm_type != RTM_IFINFO2 || m->ifm_index != index) return 0;
    out->rx = m->ifm_data.ifi_ibytes;
    out->tx = m->ifm_data.ifi_obytes;
    return 1;
}

static void *transmit(void *p) {
    Stream *s = p;
    Datagram msg;
    memcpy(msg.payload, s->payload, sizeof(s->payload));
    for (uint64_t t = s->start; t < s->end && s->sent < s->capacity; t += s->step) {
        if (mach_wait_until(t) != KERN_SUCCESS) { s->error = 1; break; }
        uint64_t now = mach_absolute_time();
        if (now >= s->end) break;
        // Never send a burst to make up for work the host could not schedule.
        if (now >= t && now - t >= s->step) {
            uint64_t skipped = (now - t) / s->step;
            s->missed_slots += skipped;
            t += skipped * s->step;
        }
        for (int i = 0; i < Batch; i++) {
            msg.seq = s->sent;
            msg.sent = mach_absolute_time();
            if (send(s->fd, &msg, sizeof(msg), 0) != sizeof(msg)) {
                s->error = 1;
                return NULL;
            }
            s->sent++;
        }
    }
    return NULL;
}

static int order(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    if (argc != 5) {
        fprintf(stderr, "paired_link TX_INTERFACE RX_INTERFACE MBPS SECONDS\n");
        return 2;
    }
    int mbps = atoi(argv[3]), seconds = atoi(argv[4]);
    if (mbps < 1 || mbps > 120 || seconds < 1 || seconds > 60) return 2;
    mach_timebase_info_data_t tb;
    if (mach_timebase_info(&tb) != KERN_SUCCESS) return 2;
    double ns_per_tick = (double)tb.numer / tb.denom;
    Endpoint tx = {0}, rx = {0};
    if (!local_endpoint(argv[1], &tx) || !local_endpoint(argv[2], &rx) || tx.index == rx.index ||
        tx.address.sin_addr.s_addr == rx.address.sin_addr.s_addr || tx.mask != rx.mask ||
        ((tx.address.sin_addr.s_addr ^ rx.address.sin_addr.s_addr) & tx.mask)) {
        fprintf(stderr, "Requires two distinct active en interfaces on one private IPv4 subnet.\n");
        return 2;
    }
    int one = 1, buffer = 512 * 1024;
    struct timeval timeout = {0, 150000};
    if (connect(tx.fd, (struct sockaddr *)&rx.address, sizeof(rx.address)) ||
        connect(rx.fd, (struct sockaddr *)&tx.address, sizeof(tx.address)) ||
        setsockopt(rx.fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer)) ||
        setsockopt(rx.fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        setsockopt(rx.fd, SOL_SOCKET, SO_TIMESTAMP_MONOTONIC, &one, sizeof(one)) ||
        setsockopt(rx.fd, IPPROTO_IP, IP_RECVIF, &one, sizeof(one))) return 2;
    Stream s = {.fd = tx.fd, .step = (uint64_t)(Batch*Bytes*8000. / mbps / ns_per_tick)};
    uint64_t duration = (uint64_t)(seconds*1e9/ns_per_tick);
    s.capacity = ((duration + s.step - 1) / s.step) * Batch;
    uint8_t *seen = calloc(s.capacity, 1);
    uint64_t *wire = calloc(s.capacity, sizeof(*wire)), *queue = calloc(s.capacity, sizeof(*queue));
    if (!seen || !wire || !queue) return 2;
    arc4random_buf(s.payload, sizeof(s.payload));
    Counts t0, t1, r0, r1;
    if (!counts(tx.index, &t0) || !counts(rx.index, &r0)) return 2;
    uint64_t received = 0, invalid = 0, duplicate = 0, last = 0, max_gap = 0;
    pthread_t thread;
    s.start = mach_absolute_time() + (uint64_t)(30e6 / ns_per_tick);
    s.end = s.start + duration;
    if (pthread_create(&thread, NULL, transmit, &s)) return 2;
    uint64_t until = s.end + (uint64_t)(250e6 / ns_per_tick);
    while (mach_absolute_time() < until) {
        Datagram msg;
        struct iovec iov = {&msg, sizeof(msg)};
        union { struct cmsghdr h; uint8_t bytes[256]; } control;
        struct msghdr h = {.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.bytes,
                           .msg_controllen = sizeof(control.bytes)};
        ssize_t n = recvmsg(rx.fd, &h, 0);
        uint64_t now = mach_absolute_time(), stamp = 0;
        if (n < 0) {
            if (errno != EAGAIN && errno != EINTR) { ++invalid; break; }
            if (now >= s.end) break;
            continue;
        }
        unsigned index = 0;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&h); c; c = CMSG_NXTHDR(&h,c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMP_MONOTONIC &&
                c->cmsg_len >= CMSG_LEN(sizeof(stamp))) memcpy(&stamp, CMSG_DATA(c), sizeof(stamp));
            if (c->cmsg_level == IPPROTO_IP && c->cmsg_type == IP_RECVIF &&
                c->cmsg_len >= CMSG_LEN(offsetof(struct sockaddr_dl, sdl_data))) {
                struct sockaddr_dl addr = {0};
                memcpy(&addr, CMSG_DATA(c), offsetof(struct sockaddr_dl, sdl_data));
                index = addr.sdl_index;
            }
        }
        if (n != sizeof(msg) || (h.msg_flags & (MSG_CTRUNC|MSG_TRUNC)) || msg.seq >= s.capacity ||
            index != rx.index || stamp < msg.sent || stamp > now || memcmp(msg.payload, s.payload, sizeof(s.payload))) {
            ++invalid;
            continue;
        }
        if (seen[msg.seq]) { ++duplicate; continue; }
        seen[msg.seq] = 1;
        if (last && stamp > last && stamp-last > max_gap) max_gap = stamp-last;
        if (stamp > last) last = stamp;
        wire[received] = stamp - msg.sent;
        queue[received] = now - stamp;
        ++received;
    }
    pthread_join(thread, NULL);
    close(tx.fd); close(rx.fd);
    if (!counts(tx.index, &t1) || !counts(rx.index, &r1) || s.error || received > s.sent ||
        t1.tx < t0.tx || r1.rx < r0.rx) return 2;
    qsort(wire, received, sizeof(*wire), order);
    qsort(queue, received, sizeof(*queue), order);
    size_t p99 = received ? (99 * received - 1) / 100 : 0;
    double ms = ns_per_tick / 1e6, scale = Bytes * 8. / (seconds * 1e6);
    int path = received && !invalid && t1.tx-t0.tx >= s.sent*Bytes && r1.rx-r0.rx >= received*Bytes;
    int loaded = s.sent*scale >= .98*mbps;
    int rc = (!path || !loaded) ? 2 : (s.sent != received || duplicate) ? 1 : 0;
    const char *status = rc == 2 ? "unverified" : rc ? "loss_or_duplicates" : "observed";
    printf("{\"tx_index\":%u,\"rx_index\":%u,\"seconds\":%d,\"target_mbps\":%d,"
           "\"sent\":%llu,\"received\":%llu,\"duplicates\":%llu,\"invalid\":%llu,"
           "\"skipped_batches\":%llu,\"tx_bytes\":%llu,\"rx_bytes\":%llu,"
           "\"offered_mbps\":%.3f,\"received_mbps\":%.3f,\"path_verified\":%s,"
           "\"status\":\"%s\",\"lost\":%llu,",
           tx.index, rx.index, seconds, mbps, s.sent, received, duplicate, invalid, s.missed_slots,
           t1.tx-t0.tx, r1.rx-r0.rx, s.sent*scale, received*scale, path ? "true" : "false",
           status, s.sent - received);
    if (received)
        printf("\"send_to_kernel_p99_ms\":%.3f,\"kernel_to_user_p99_ms\":%.3f,\"max_ingress_gap_ms\":%.3f}\n",
               wire[p99]*ms, queue[p99]*ms, max_gap*ms);
    else
        puts("\"timings\":null}");
    free(wire); free(queue); free(seen);
    return rc;
}
