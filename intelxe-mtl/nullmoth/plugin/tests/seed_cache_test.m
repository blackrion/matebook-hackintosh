// clang -fobjc-arc -Wall -Wextra -Werror tests/seed_cache_test.m -framework Foundation -o /tmp/seed_test && /tmp/seed_test
// Use real trusted system directories so isolated mode would open and hit if isolation were missing.
#define NVMTL_SPVCACHE_DIR "/Library/GPUBundles/nvmtl/spvcache"
#define NVMTL_AIRCACHE_DIR "/Library/GPUBundles/nvmtl/aircache"
#include <stdlib.h>
static unsigned allocations;
static void *count_malloc(size_t n) { allocations++; return malloc(n); }
#define malloc count_malloc
#include "../nvmtl_cache_file.h"
#undef malloc
#include "../nvmtl_seed_cache.h"
#include <assert.h>

static unsigned logs, lookups;
void nvlog(const char *fmt, ...) { (void)fmt; logs++; }
static NSString *local;
static NSString *nvmtl_spv_local_path(NSString *name) {
    lookups++;
    return nvmtl_seed_reserved(local) ? nil : [local stringByAppendingPathComponent:name];
}

static void check(NSString *mode) {
    char tmp[PATH_MAX];
    assert([[NSHomeDirectory() stringByAppendingPathComponent:@".nvmtl-seed.XXXXXX"]
            getFileSystemRepresentation:tmp maxLength:sizeof tmp]);
    assert(mkdtemp(tmp));
    NSString *root = @(tmp), *seed = [root stringByAppendingPathComponent:@"seed"];
    local = [root stringByAppendingPathComponent:@"user"];
    assert(!mkdir(seed.fileSystemRepresentation, 0755));
    assert(!mkdir(local.fileSystemRepresentation, 0700));
    unsetenv("NVMTL_NO_SEED_CACHE");
    unsetenv("NVMTL_SEED_SPVCACHE");
    setenv("NVMTL_SPVCACHE", local.fileSystemRepresentation, 1);
    setenv("NVMTL_SEED_AIRCACHE", seed.fileSystemRepresentation, 1);
    if (![mode isEqual:@"isolated"]) setenv("NVMTL_SEED_SPVCACHE", seed.fileSystemRepresentation, 1);
    NSString *hex = [@"a" stringByPaddingToLength:64 withString:@"a" startingAtIndex:0];
    NSString *name = [NSString stringWithFormat:@"%@.fc1.sha256-%@-u2.c3.spv", hex, hex];
    const char *a = [seed stringByAppendingPathComponent:name].fileSystemRepresentation;
    const char *b = [local stringByAppendingPathComponent:name].fileSystemRepresentation;
    uint32_t words[5] = {0x07230203, 1, 0, 0, 0};
    NSData *first = [NSData dataWithBytes:words length:sizeof words];
    words[1]++;
    NSData *second = [NSData dataWithBytes:words length:sizeof words];
    assert(!nvmtl_cf_write(a, first.bytes, first.length));
    assert(!nvmtl_cf_write(b, second.bytes, second.length));
    if ([mode isEqual:@"disabled"]) setenv("NVMTL_NO_SEED_CACHE", "1", 1);
    if ([mode isEqual:@"unsafe"]) assert(!chmod(seed.fileSystemRepresentation, 0775));
    if ([mode isEqual:@"parent"]) assert(!chmod(tmp, 0775));
    if ([mode isEqual:@"trim"]) {
        assert(nvmtl_spvcache_is_entry_name(name.UTF8String));
        assert(nvmtl_spvcache_is_entry_name([name stringByAppendingString:@".refused"].UTF8String));
        assert(nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.kernel.private-123-1a2b-u2.c3.spv", hex].UTF8String));
        assert(nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.fc1.sha256-%@-u2-as1-sr.c3.spv", hex, hex].UTF8String));
        assert(!nvmtl_spvcache_is_entry_name("unrelated.c3.spv"));
        assert(!nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.backup.private-notes.c3.spv", hex].UTF8String));
        assert(!nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.fc1.sha256-%@-unknown.c3.spv", hex, hex].UTF8String));
        assert(!nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.fc1.sha256-%@-u2-u2.c3.spv", hex, hex].UTF8String));
        assert(!nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.fc1.sha256-%@-as1-u2.c3.spv", hex, hex].UTF8String));
        assert(!nvmtl_spvcache_is_entry_name([NSString stringWithFormat:@"%@.kernel.private-123-1234567890abcdef0-u2.c3.spv", hex].UTF8String));
        assert(!nvmtl_spvcache_is_entry_name([name stringByAppendingString:@".tmp-1"].UTF8String));
        const char *other = [local stringByAppendingPathComponent:@"unrelated.txt"].fileSystemRepresentation;
        int fd = open(other, O_CREAT | O_WRONLY, 0600);
        assert(fd >= 0 && !ftruncate(fd, 2 << 20));
        close(fd);
        setenv("NVMTL_SPVCACHE_MAX_MB", "1", 1);
        nvmtl_spvcache_trim_now(local.fileSystemRepresentation);
        assert(!access(b, F_OK));
        assert(!truncate(b, 2 << 20));
        nvmtl_spvcache_trim_now(local.fileSystemRepresentation);
        struct stat sb;
        assert(access(b, F_OK) && !stat(other, &sb) && sb.st_size == (2 << 20));
        // Trim must never touch a reserved seed directory.
        assert(!truncate(a, 2 << 20));
        nvmtl_spvcache_trim_now(seed.fileSystemRepresentation);
        assert(!access(a, F_OK));
    } else if ([mode isEqual:@"bound"]) {
        assert(nvmtl_seed_has_spv(name));
        // Replace the already-chosen local directory path with the bound seed directory (simulating rename after cache dir selection).
        assert(!rmdir(local.fileSystemRepresentation) || [[NSFileManager defaultManager] removeItemAtPath:local error:nil]);
        assert(!rename(seed.fileSystemRepresentation, local.fileSystemRepresentation));
        assert(!mkdir(seed.fileSystemRepresentation, 0755));
        assert([nvmtl_cache_read(name) isEqual:first]);
        // Bound seed directory must remain protected by (dev, ino) against reserved check, trim, local_read unlink, and local_open_dir writes!
        assert(nvmtl_seed_reserved(local));
        NSString *movedFile = [local stringByAppendingPathComponent:name];
        assert(!nvmtl_local_read_raw(movedFile, 64u << 20));
        assert(!truncate(movedFile.fileSystemRepresentation, 1));
        assert(!nvmtl_local_read(movedFile) && !access(movedFile.fileSystemRepresentation, F_OK));
        char leaf[NAME_MAX + 1];
        assert(nvmtl_local_open_dir(movedFile, leaf) < 0);
        assert(!truncate(movedFile.fileSystemRepresentation, 2 << 20));
        setenv("NVMTL_SPVCACHE_MAX_MB", "1", 1);
        nvmtl_spvcache_trim_now(local.fileSystemRepresentation);
        assert(!access(movedFile.fileSystemRepresentation, F_OK));
    } else if ([mode isEqual:@"denied"]) {
        assert(!chmod(a, 0000));
        assert([nvmtl_cache_read(name) isEqual:second]);
        assert(!chmod(a, 0644));
        nvmtl_seed_error(YES, EPERM);
        assert(!atomic_load(&gSeedDenied[NO]));
        assert(!nvmtl_seed_has_spv(name));
        assert([nvmtl_cache_read(name) isEqual:second] && logs == 1 && atomic_load(&gSeedDenied[YES]));
    } else if ([mode isEqual:@"same"]) {
        local = [root stringByAppendingPathComponent:@"alias"];
        assert(!symlink(seed.fileSystemRepresentation, local.fileSystemRepresentation));
        setenv("NVMTL_SPVCACHE", local.fileSystemRepresentation, 1);
        // Relative alias via chdir must also be recognized as reserved.
        char prevCwd[PATH_MAX];
        assert(getcwd(prevCwd, sizeof prevCwd));
        assert(!chdir(root.fileSystemRepresentation));
        assert(nvmtl_seed_reserved(@"seed"));
        assert(nvmtl_seed_reserved(@"alias"));
        assert(!chdir(prevCwd));
        assert([nvmtl_cache_read(name) isEqual:first] && !lookups);
        assert(!truncate(a, 1));
        assert(!nvmtl_cache_read(name) && !access(a, F_OK) && lookups == 1);
    } else if ([mode isEqual:@"isolated"]) {
        // Positively prove the default root can be opened before asserting explicit NVMTL_SPVCACHE isolates it.
        int defFd = nvmtl_seed_open_dir(NVMTL_SPVCACHE_DIR, YES, NULL, NULL);
        assert(defFd >= 0);
        close(defFd);
        assert(!nvmtl_seed_dir(YES));
        assert([nvmtl_cache_read(name) isEqual:second] && lookups == 1 && logs == 0);
    } else if ([mode isEqual:@"normal"]) {
        assert([nvmtl_cache_read(name) isEqual:first] && !lookups);
        int dir = nvmtl_seed_dir(YES)->fd;
        assert(nvmtl_seed_has_spv(name) && !nvmtl_seed_has_spv(@"missing"));
        // Unaligned SPIR-V payload (37 bytes total = 21 payload + 16 footer) must fail lightweight precheck.
        NSString *unaligned = [name stringByReplacingOccurrencesOfString:@".fc1." withString:@".vertex."];
        const char *ua = [seed stringByAppendingPathComponent:unaligned].fileSystemRepresentation;
        int ufd = open(ua, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        assert(ufd >= 0 && !ftruncate(ufd, 37));
        close(ufd);
        assert(!nvmtl_seed_has_spv(unaligned));
        assert(!unlink(ua));
        assert(!chmod(a, 0666));
        assert(!nvmtl_seed_has_spv(name) && !nvmtl_seed_read(name, YES) && !access(a, F_OK));
        assert(!chmod(a, 0644));
        assert(!truncate(a, NVMTL_SEED_SPV_MAX + 1));
        unsigned before = allocations;
        assert(!nvmtl_seed_has_spv(name) && !nvmtl_seed_read(name, YES) && allocations == before);
        assert(!unlink(a));
        NSString *refl = [name stringByReplacingOccurrencesOfString:@".fc1." withString:@".refl1."];
        NSData *json = [NSJSONSerialization dataWithJSONObject:@{@"x":@1} options:0 error:nil];
        assert(!nvmtl_cf_write([seed stringByAppendingPathComponent:refl].fileSystemRepresentation, json.bytes, json.length));
        assert([nvmtl_seed_read(refl, YES) isEqual:json]);
        assert(!nvmtl_cf_write(a, json.bytes, json.length));
        assert([nvmtl_seed_read(name, YES) isEqual:json] && [nvmtl_cache_read(name) isEqual:second]);
        assert(!unlink(a));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n" dataUsingEncoding:NSUTF8StringEncoding]));
        // Truncated right after function closing brace, only !air.version, missing direct or transitive referenced nodes must be rejected.
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.version = !{!0}\n!0 = !{i32 2}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!0}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!0}\n!0 = !{ptr @f, !1, !2}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!0}\n!0 = !{ptr @f, !1}\n!1 = !{!2}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!0}\n!0 = !{ptr @f, !1}\n!1 = !{!2}\n!2 = !{}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        // Production visible-function tags (!air.visible, !air.ci, !air.intersection) must be accepted when closed.
        assert(nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.visible = !{!0}\n!0 = !{ptr @f}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.ci = !{!0}\n!0 = !{ptr @f}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.intersection = !{!0}\n!0 = !{ptr @f}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.visible_functions = !{!0}\n!0 = !{ptr @f}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        // Huge/overflow metadata IDs must be rejected cleanly without NSRangeException; quoted strings and comments must be ignored.
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!9223372036854775807}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(!nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!99999999999999999999999}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert(nvmtl_seed_air_text([@"define void @f() {\n  ret void\n}\n!air.kernel = !{!0} ; !999\n!0 = !{ptr @f, !\"arg!999\", !\"esc\\\"!888\"}\n" dataUsingEncoding:NSUTF8StringEncoding]));
        assert([nvmtl_cache_read(name) isEqual:second]);
        assert([@"AIR" writeToFile:[seed stringByAppendingPathComponent:@"a.ll"] atomically:NO encoding:NSUTF8StringEncoding error:nil]);
        assert([nvmtl_seed_read(@"a.ll", NO) isEqual:[@"AIR" dataUsingEncoding:NSUTF8StringEncoding]]);
        NSArray *rawNames = @[@"a.ll", @"index.plist", @"lk1-test.bin"];
        const size_t limits[] = {64u << 20, 16u << 20, sizeof(nvmtl_lk1_rec)};
        for (NSUInteger i = 0; i < rawNames.count; i++) {
            const char *file = [seed stringByAppendingPathComponent:rawNames[i]].fileSystemRepresentation;
            int fd = open(file, O_WRONLY | O_CREAT, 0600);
            assert(fd >= 0 && !ftruncate(fd, limits[i] + 1));
            close(fd);
            before = allocations;
            assert(!nvmtl_seed_read(rawNames[i], NO) && allocations == before && !access(file, F_OK));
        }
        assert(!symlink(b, a));
        assert(!nvmtl_seed_has_spv(name) && !nvmtl_seed_read(name, YES));
        assert(!unlink(a));
        const int positions[] = {-1, 20, 24, 0};
        const nvmtl_cf_status expected[] = {NVMTL_CF_SHORT, NVMTL_CF_NO_FOOTER, NVMTL_CF_LENGTH, NVMTL_CF_HASH};
        for (int i = 0; i < 4; i++) {
            assert(!nvmtl_cf_write(a, first.bytes, first.length));
            int fd = open(a, O_WRONLY);
            assert(fd >= 0);
            if (!i) assert(!ftruncate(fd, 1));
            else assert(pwrite(fd, "x", 1, positions[i]) == 1);
            close(fd);
            nvmtl_cf_status st;
            if (i == 3) assert(nvmtl_seed_has_spv(name)); // metadata only, even on hash mismatch
            assert(!nvmtl_cf_read_at(dir, name.UTF8String, NVMTL_SEED_SPV_MAX, 0, NULL, &st, NVMTL_CF_SEED) && st == expected[i]);
            assert([nvmtl_cache_read(name) isEqual:second] && !access(a, F_OK));
            assert(!nvmtl_cf_read(a, NULL, &st) && st == expected[i] && access(a, F_OK));
        }
        assert(!mkfifo(a, 0600));
        assert(!nvmtl_seed_read(name, YES) && !access(a, F_OK));
    } else {
        assert([nvmtl_cache_read(name) isEqual:second]);
        assert(!nvmtl_seed_dir(YES));
        assert(logs == (([mode isEqual:@"unsafe"] || [mode isEqual:@"parent"]) ? 1u : 0u));
    }
    assert([[NSFileManager defaultManager] removeItemAtPath:root error:nil]);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2) { check(@(argv[1])); return 0; }
        for (NSString *mode in @[@"normal", @"same", @"disabled", @"isolated", @"unsafe", @"parent", @"denied", @"bound", @"trim"]) {
            NSTask *task = [NSTask new];
            task.executableURL = [NSURL fileURLWithPath:@(argv[0])];
            task.arguments = @[mode];
            assert([task launchAndReturnError:nil]);
            [task waitUntilExit];
            assert(task.terminationStatus == 0);
            printf("%s passed\n", mode.UTF8String);
        }
    }
}
