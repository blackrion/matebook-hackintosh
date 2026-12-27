#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <dlfcn.h>
#include <unistd.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <fcntl.h>

typedef OSStatus (*RegisterDir)(CFURLRef);
typedef OSStatus (*CopyList)(CFDictionaryRef, CFArrayRef *);

static void listCodecs(NSMutableDictionary *report, BOOL decode, NSString *identifier) {
    CopyList copy = decode ? (CopyList)dlsym(RTLD_DEFAULT, "VTCopyVideoDecoderList")
                           : VTCopyVideoEncoderList;
    CFStringRef const *key = decode ? dlsym(RTLD_DEFAULT, "kVTVideoDecoderList_DecoderID")
                              : &kVTVideoEncoderList_EncoderID;
    if (!copy || !key) { report[@"list_status"] = @"unavailable"; return; }
    CFArrayRef result = NULL;
    report[@"list_status"] = @(copy(NULL, &result));
    NSArray *items = CFBridgingRelease(result);
    NSString *dynamicID = [identifier stringByAppendingFormat:@".%@", report[@"codec"]];
    for (NSDictionary *item in items) {
        NSString *value = item[(__bridge NSString *)*key];
        if ([value isEqual:identifier] || (decode && [value isEqual:dynamicID])) {
            report[@"matched_id"] = value;
            break;
        }
    }
    report[@"listed"] = report[@"matched_id"] ? @YES : @NO;
    report[@"count"] = @(items.count);
}

static void createSession(NSMutableDictionary *report, BOOL decode, FourCharCode codec) {
    if (decode) {
        CMVideoFormatDescriptionRef format = NULL;
        OSStatus status = CMVideoFormatDescriptionCreate(NULL, codec, 1280, 720, NULL, &format);
        report[@"format_status"] = @(status);
        if (status) return;
        VTDecompressionSessionRef session = NULL;
        status = VTDecompressionSessionCreate(NULL, format, NULL, NULL, NULL, &session);
        report[@"create_status"] = @(status);
        if (session) { VTDecompressionSessionInvalidate(session); CFRelease(session); }
        CFRelease(format);
    } else {
        NSDictionary *spec = @{(__bridge NSString *)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder: @YES};
        VTCompressionSessionRef session = NULL;
        report[@"create_status"] = @(VTCompressionSessionCreate(NULL, 1280, 720, codec,
            (__bridge CFDictionaryRef)spec, NULL, NULL, NULL, NULL, &session));
        if (session) { VTCompressionSessionInvalidate(session); CFRelease(session); }
    }
}

// Independent positive control. Resolve the factory named in the built plist.
// Only VideoToolbox invokes it, never the probe.
static OSStatus registerInfo(NSURL *url, NSString *identifier, BOOL decode, FourCharCode codec) {
    NSBundle *bundle = [NSBundle bundleWithURL:url];
    for (NSDictionary *item in bundle.infoDictionary[@"CMClassImplementations"]) {
        if (![item[@"CMClassImplementationID"] isEqual:identifier]) continue;
        NSString *symbol = item[@"CMFactoryFunction"];
        if (!bundle.executablePath || !symbol.length ||
            ![item[@"CMMatchingInfo"][@"VTCodecType"] isEqual:(decode ? @DECODER : @ENCODER)])
            return -4;
        void *handle = dlopen(bundle.executablePath.fileSystemRepresentation, RTLD_NOW | RTLD_LOCAL);
        if (!handle) return -1;
        void *factory = dlsym(handle, symbol.UTF8String);
        typedef OSStatus (*RegisterInfo)(FourCharCode, CFDictionaryRef, void *);
        RegisterInfo reg = (RegisterInfo)dlsym(RTLD_DEFAULT, decode ?
            "VTRegisterVideoDecoderWithInfo" : "VTRegisterVideoEncoderWithInfo");
        if (!factory || !reg) return -2;
        NSMutableDictionary *attributes = [item mutableCopy];
        [attributes addEntriesFromDictionary:item[@"CMMatchingInfo"]];
        return reg(codec, (__bridge CFDictionaryRef)attributes, factory);
    }
    return -3;
}

static int run(BOOL decode, BOOL list, NSURL *directory, BOOL info) {
    NSString *role = decode ? @"decoder" : @"encoder";
    NSString *identifier = [@"org.hacktion.vt.discovery." stringByAppendingString:role];
    NSString *codec = decode ? @DECODER : @ENCODER;
    NSMutableDictionary *report = [@{@"pid": @(getpid()), @"role":role, @"codec":codec,
        @"id":identifier, @"mode":info ? @"register-info" : directory ? @"register-dir" : @"cold",
        @"action":list ? @"list" : @"create"} mutableCopy];
    NSString *path = NSProcessInfo.processInfo.environment[@"VT_DISCOVERY_LOG"];
    if (!path.length) path = @"/tmp/vt-discovery-probe.jsonl";
    unsigned long long offset = [[NSFileManager.defaultManager attributesOfItemAtPath:path error:nil] fileSize];
    uint32_t raw;
    memcpy(&raw, codec.UTF8String, sizeof(raw));
    FourCharCode type = CFSwapInt32BigToHost(raw);
    if (info) {
        report[@"register_status"] = @(registerInfo(directory, identifier, decode, type));
    } else if (directory) {
        RegisterDir reg = (RegisterDir)dlsym(RTLD_DEFAULT, decode ?
            "VTRegisterVideoDecoderBundleDirectory" : "VTRegisterVideoEncoderBundleDirectory");
        report[@"register_status"] = reg ? @(reg((__bridge CFURLRef)directory)) : @"unavailable";
    }
    if (list) listCodecs(report, decode, identifier);
    else createSession(report, decode, type);

    NSMutableArray *events = [NSMutableArray array];
    int fd = open(path.fileSystemRepresentation, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
        NSFileHandle *log = [[NSFileHandle alloc] initWithFileDescriptor:fd closeOnDealloc:YES];
        [log seekToFileOffset:offset];
        NSString *lines = [[NSString alloc] initWithData:[log readDataOfLength:65536] encoding:NSUTF8StringEncoding];
        for (NSString *line in [lines componentsSeparatedByString:@"\n"]) {
            if (!line.length) continue;
            NSMutableDictionary *event = [NSJSONSerialization JSONObjectWithData:
                [line dataUsingEncoding:NSUTF8StringEncoding] options:NSJSONReadingMutableContainers error:nil];
            if (![event isKindOfClass:NSDictionary.class]) continue;
            event[@"local"] = @([event[@"pid"] isEqual:report[@"pid"]]);
            NSString *process = event[@"process_path"];
            NSString *host = [event[@"local"] boolValue] ? @"probe" : @"other";
            if ([process isKindOfClass:NSString.class] &&
                [@[@"VTDecoderXPCService", @"VTEncoderXPCService"] containsObject:process.lastPathComponent])
                host = process.lastPathComponent;
            event[@"host"] = host;
            [events addObject:event];
        }
    } else {
        if (fd >= 0) close(fd);
        report[@"log_unavailable"] = @YES;
    }
    report[@"nvmtl_loaded"] = @NO;
    for (uint32_t i = 0; i < _dyld_image_count(); ++i) {
        const char *name = _dyld_get_image_name(i);
        if (name && strstr(name, "/NVMTLDriver.bundle/")) report[@"nvmtl_loaded"] = @YES;
    }
    report[@"events"] = events;
    NSData *json = [NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingWithoutEscapingSlashes error:nil];
    if (!json) return 1;
    puts([[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding].UTF8String);
    return 0;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        NSArray *args = NSProcessInfo.processInfo.arguments;
        if (argc >= 3 && !strcmp(argv[1], "--child")) {
            int i = atoi(argv[2]);
            return run(i % 2 == 0, i >= 2, argc == 5 ?
                [NSURL fileURLWithPath:args[4] isDirectory:YES] : nil, argc == 5 && !strcmp(argv[3], "--register-info"));
        }
        if (argc != 1 && !(argc == 3 && (!strcmp(argv[1], "--register-dir") || !strcmp(argv[1], "--register-info")))) {
            fprintf(stderr, "usage: %s [--register-dir PATH | --register-info BUNDLE]\n", argv[0]);
            return 2;
        }
        int failures = 0;
        for (int i = 0; i < 4; ++i) {
            NSTask *task = [NSTask new];
            task.executableURL = NSBundle.mainBundle.executableURL;
            task.arguments = [@[@"--child", @(i).stringValue] arrayByAddingObjectsFromArray:
                [args subarrayWithRange:NSMakeRange(1, argc - 1)]];
            NSError *error = nil;
            if (![task launchAndReturnError:&error]) { NSLog(@"%@", error); return 1; }
            NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:12];
            while (task.running && deadline.timeIntervalSinceNow > 0)
                [NSThread sleepForTimeInterval:0.02];
            if (task.running) {
                fprintf(stderr, "child %d timed out (pid %d)\n", i, task.processIdentifier);
                kill(task.processIdentifier, SIGKILL);
            }
            [task waitUntilExit];
            failures += task.terminationStatus != 0;
        }
        return failures != 0;
    }
}
