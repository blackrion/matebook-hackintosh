// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <time.h>

static inline BOOL nvmtl_pool_enabled(const char *env, BOOL integrated, unsigned vendor) {
    if (env && !strcmp(env, "0")) return NO;
    if (env && !strcmp(env, "1")) return YES;
    return integrated && vendor == 0x8086;
}

typedef struct { void *base; size_t row, height, alloc; } NVSurfIdentity;
// Attached to the root, so even a live weak-cache hit after eviction can be validated.
@interface NVSurfRecord : NSObject {
@public NVSurfIdentity identity;
    size_t bytes;
    uint64_t used;
    BOOL resident, probed, missCreate;
    uint32_t missSeed;
}
@end
@implementation NVSurfRecord @end
static char nvmtl_record_key;
static inline NVSurfRecord *nvmtl_record(id root) {
    return root ? objc_getAssociatedObject(root, &nvmtl_record_key) : nil;
}

static inline BOOL nvmtl_probe_private(NVSurfRecord *r, BOOL wsWriter, BOOL writer, uint32_t seed) {
    if (wsWriter && r && r->probed && r->missCreate) return NO;
    return !r || !r->probed || (writer && !r->missCreate) || r->missSeed != seed;
}

// All mutations are serialized by the device monitor. The caller owns retired
// through monitor exit: the last release may wait for a Vulkan upload.
@interface NVSurfPool : NSObject {
@public NSMutableArray *lru;
    size_t liveBytes, budget;
    NSUInteger limit;
    uint64_t ttlNs;
    unsigned long long hits, misses, ttl, cap, bytes, mismatch, pressure;
    dispatch_source_t warning, timer;
}
- (instancetype)initWithProcess:(const char *)name;
- (instancetype)init NS_UNAVAILABLE;
@end
@implementation NVSurfPool
- (instancetype)initWithProcess:(const char *)name {
    if ((self = [super init])) {
        BOOL ws = name && !strcmp(name, "WindowServer");
        lru = [NSMutableArray new];
        limit = ws ? 256 : 128;
        budget = (ws ? 256 : 128) << 20;
        ttlNs = 2 * NSEC_PER_SEC;
    }
    return self;
}
- (void)dealloc {
    if (warning) dispatch_source_cancel(warning);
    if (timer) dispatch_source_cancel(timer);
}
- (void)drop:(NSUInteger)i retired:(NSMutableArray *)retired {
    id root = lru[i];
    [retired addObject:root];
    NVSurfRecord *r = nvmtl_record(root);
    r->resident = NO;
    liveBytes -= r->bytes;
    [lru removeObjectAtIndex:i];
}
- (void)retire:(id)root into:(NSMutableArray *)retired {
    NSUInteger i = [lru indexOfObjectIdenticalTo:root];
    if (i != NSNotFound) [self drop:i retired:retired];
    else [retired addObject:root];
}
- (void)trim:(uint64_t)now lost:(BOOL)lost pressure:(BOOL)warn retired:(NSMutableArray *)retired {
    while (lru.count) {
        if (warn) pressure++;
        else if (!lost) {
            if (now - nvmtl_record(lru[0])->used < ttlNs) break;
            ttl++;
        }
        [self drop:0 retired:retired];
    }
}
- (BOOL)lookup:(id)root identity:(NVSurfIdentity)s now:(uint64_t)now retired:(NSMutableArray *)retired {
    [self trim:now lost:NO pressure:NO retired:retired];
    NVSurfRecord *r = nvmtl_record(root);
    NSUInteger i = r ? [lru indexOfObjectIdenticalTo:root] : NSNotFound;
    if (r && (s.base != r->identity.base || s.row != r->identity.row ||
              s.height != r->identity.height || s.alloc != r->identity.alloc)) {
        if (i != NSNotFound) [self drop:i retired:retired];
        else [retired addObject:root];
        mismatch++; misses++;
        return NO;
    }
    if (i != NSNotFound) {
        hits++;
        r->used = now;
        [lru removeObjectAtIndex:i];
        [lru addObject:root];
    } else misses++;
    return YES;
}
- (void)keep:(id)root identity:(NVSurfIdentity)s bytes:(size_t)n now:(uint64_t)now retired:(NSMutableArray *)retired {
    if (!n || n > budget) return;
    NVSurfRecord *r = nvmtl_record(root);
    if (r && r->resident) return;
    while (lru.count >= limit || liveBytes + n > budget) {
        if (lru.count >= limit) cap++; else bytes++;
        [self drop:0 retired:retired];
    }
    if (!r) {
        r = [NVSurfRecord new];
        r->identity = s;
        objc_setAssociatedObject(root, &nvmtl_record_key, r, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    r->resident = YES;
    r->bytes = n;
    r->used = now;
    liveBytes += n;
    [lru addObject:root];
    if (timer && lru.count == 1)
        dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, ttlNs), DISPATCH_TIME_FOREVER, ttlNs / 20);
}
- (void)service:(id)device pressure:(BOOL)warn lost:(BOOL)lost {
    if (!device) return;
    __attribute__((objc_precise_lifetime)) NSMutableArray *retired = [NSMutableArray new];
    @try {
        @synchronized (device) {
            uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
            [self trim:now lost:lost pressure:warn retired:retired];
            if (timer && lru.count) {
                uint64_t remaining = ttlNs - (now - nvmtl_record(lru[0])->used);
                dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, remaining), DISPATCH_TIME_FOREVER, ttlNs / 20);
            }
        }
    } @finally {
        [retired removeAllObjects];
    }
}
- (void)observe:(id)device lost:(BOOL (^)(void))lost {
    __weak id owner = device;
    __weak NVSurfPool *pool = self;
    dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
    warning = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
        DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, q);
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    if (warning) {
        dispatch_source_set_event_handler(warning, ^{ [pool service:owner pressure:YES lost:NO]; });
        dispatch_resume(warning);
    }
    if (timer) {
        dispatch_source_set_event_handler(timer, ^{ [pool service:owner pressure:NO lost:lost()]; });
        dispatch_resume(timer);
    }
}
@end
