// clang -fobjc-arc -Wall -Wextra -Werror tests/surf_pool_test.m -framework Foundation -o /tmp/surf_pool_test
#import "../nvmtl_surf_pool.h"
#import <objc/objc-sync.h>
#include <stdlib.h>
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); abort(); } } while (0)

static NSObject *device;
static unsigned destroyed;
static dispatch_semaphore_t retiredSignal;
@interface Root : NSObject @end
@implementation Root
- (void)dealloc {
    CHECK(objc_sync_exit(device) == OBJC_SYNC_NOT_OWNING_THREAD_ERROR);
    destroyed++;
    if (retiredSignal) dispatch_semaphore_signal(retiredSignal);
}
@end
@interface View : NSObject {
@public Root *parent;
    NSString *label;
    unsigned usage, swizzle;
}
@end
@implementation View @end

static NSMapTable *cache;
static NVSurfPool *pool;
static NVSurfIdentity original = {(void *)1, 256, 64, 16384};

// Stand in for the GPU image and view. Use the real weak map, policy and retirement path.
static View *wrap_ex(unsigned sid, NVSurfIdentity s, size_t bytes, uint64_t now, unsigned usage, unsigned swizzle, BOOL throwAfter) {
    __attribute__((objc_precise_lifetime)) NSMutableArray *retired = [NSMutableArray new];
    @try {
        @synchronized (device) {
            Root *root = [cache objectForKey:@(sid)];
            if (![pool lookup:root identity:s now:now retired:retired]) root = nil;
            if (!root) {
                root = [Root new];
                [cache setObject:root forKey:@(sid)];
            }
            [pool keep:root identity:s bytes:bytes now:now retired:retired];
            if (throwAfter) {
                root = nil;
                @throw [NSException exceptionWithName:@"TestExc" reason:@"simulated" userInfo:nil];
            }
            View *v = [View new];
            v->parent = root;
            v->usage = usage;
            v->swizzle = swizzle;
            return v;
        }
    } @finally {
        [retired removeAllObjects];
    }
}
static View *wrap(unsigned sid, NVSurfIdentity s, size_t bytes, uint64_t now, unsigned usage, unsigned swizzle) {
    return wrap_ex(sid, s, bytes, now, usage, swizzle, NO);
}
static void populate(unsigned sid, size_t n, uint64_t now) {
    @autoreleasepool { (void)wrap(sid, original, n, now, 1, 1); }
}
static void trim(uint64_t now) {
    __attribute__((objc_precise_lifetime)) NSMutableArray *retired = [NSMutableArray new];
    @synchronized (device) { [pool trim:now lost:NO pressure:NO retired:retired]; }
}
int main(void) {
    @autoreleasepool {
        CHECK(nvmtl_pool_enabled(NULL, YES, 0x8086));
        CHECK(!nvmtl_pool_enabled(NULL, NO, 0x8086));
        CHECK(!nvmtl_pool_enabled(NULL, YES, 0x1002));

        CHECK(!nvmtl_pool_enabled("0", YES, 0x8086));
        CHECK(nvmtl_pool_enabled("1", NO, 0));
        device = [NSObject new];
        cache = [NSMapTable strongToWeakObjectsMapTable];
        pool = [[NVSurfPool alloc] initWithProcess:"WindowServer"];
        CHECK(pool->limit == 256 && pool->budget == 256 << 20 && pool->ttlNs == 2 * NSEC_PER_SEC);
        pool = [[NVSurfPool alloc] initWithProcess:"Chrome GPU"];
        CHECK(pool->limit == 128 && pool->budget == 128 << 20 && pool->ttlNs == 2 * NSEC_PER_SEC);
        @autoreleasepool {
            View *a = wrap(1, original, 64, 0, 4, 2);
            a->label = @"A";
            View *b = wrap(1, original, 64, 1, 0, 3);
            CHECK(a != b && a->parent == b->parent && !b->label);
            CHECK(a->usage == 4 && !b->usage && a->swizzle == 2 && b->swizzle == 3);
            CHECK(pool->hits == 1 && pool->misses == 1 && pool->liveBytes == 64);
        }
        NVSurfIdentity s = original;
        for (unsigned i = 0; i < 4; i++) {
            if (!i) s.base = (void *)2;
            if (i == 1) s.row++;
            if (i == 2) s.height++;
            if (i == 3) s.alloc++;
            unsigned before = destroyed;
            @autoreleasepool { (void)wrap(1, s, 64, i + 2, 0, 0); }
            CHECK(pool->mismatch == i + 1 && destroyed == before + 1 && pool->lru.count == 1);
        }
        trim(2 * NSEC_PER_SEC + 4);
        CHECK(pool->lru.count == 1);
        trim(2 * NSEC_PER_SEC + 5);
        CHECK(pool->ttl == 1 && !pool->liveBytes && destroyed == 5);
        for (unsigned i = 0; i < 128; i++) populate(i, 1, i);
        populate(0, 1, 128);
        populate(128, 1, 129);
        CHECK(pool->cap == 1 && pool->liveBytes == 128 && pool->lru.count == 128);
        @autoreleasepool { CHECK([cache objectForKey:@0] && ![cache objectForKey:@1]); }
        [pool service:device pressure:YES lost:NO];
        CHECK(pool->pressure == 128 && !pool->liveBytes && destroyed == 134);
        populate(1, 64 << 20, 1);
        populate(2, 64 << 20, 2);
        CHECK(pool->liveBytes == pool->budget);
        populate(3, 100 << 20, 3);
        CHECK(pool->bytes == 2 && pool->liveBytes == 100 << 20);
        populate(4, pool->budget + 1, 4);
        CHECK(pool->lru.count == 1 && pool->bytes == 2);
        [pool service:device pressure:NO lost:YES];
        CHECK(!pool->lru.count && !pool->liveBytes && destroyed == 138);
        // Weak-cache hit while alias is held after pressure eviction must re-pool without double accounting.
        @autoreleasepool {
            View *held = wrap(9, original, 128, 100, 1, 1);
            [pool service:device pressure:YES lost:NO];
            CHECK(!pool->lru.count && !pool->liveBytes && destroyed == 138);
            View *again = wrap(9, original, 128, 101, 2, 2);
            CHECK(again->parent == held->parent && pool->lru.count == 1 && pool->liveBytes == 128);
        }
        [pool service:device pressure:YES lost:NO];
        CHECK(!pool->lru.count && !pool->liveBytes && destroyed == 139);
        // Exception path without -fobjc-arc-exceptions must still retire evicted roots outside the lock.
        populate(10, 64 << 20, 200);
        populate(11, 64 << 20, 201);
        unsigned beforeExc = destroyed;
        BOOL caught = NO;
        @try { (void)wrap_ex(12, original, 100 << 20, 202, 1, 1, YES); }
        @catch (NSException *e) { (void)e; caught = YES; }
        CHECK(caught && destroyed == beforeExc + 2 && pool->lru.count == 1 && pool->liveBytes == (100 << 20));
        [pool service:device pressure:YES lost:NO];
        CHECK(!pool->lru.count && !pool->liveBytes && destroyed == beforeExc + 3);
        // No more lookups: the one-shot dispatch source must still release the root.
        retiredSignal = dispatch_semaphore_create(0);
        [pool observe:device lost:^BOOL{ return NO; }];
        populate(5, 64, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        CHECK(!dispatch_semaphore_wait(retiredSignal, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)));
        @synchronized (device) { CHECK(pool->ttl == 2 && !pool->liveBytes && destroyed == beforeExc + 4); }
        puts("surf_pool_test: PASS");
    }
}
