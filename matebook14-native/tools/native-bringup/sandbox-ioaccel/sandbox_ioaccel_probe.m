#import <Foundation/Foundation.h>
#import <IOKit/IOKitLib.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <unistd.h>

static const char *driver = "/Library/GPUBundles/NVMTLDriver.bundle/Contents/MacOS/NVMTLDriver";

static NSString *kr(kern_return_t result) {
    return [NSString stringWithFormat:@"0x%08x", (unsigned)result];
}

static NSDictionary *service(NSString *name, NSArray<NSNumber *> *types) {
    errno = 0;
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(name.UTF8String));
    int matchErrno = errno;
    NSMutableDictionary *opens = [NSMutableDictionary dictionary];
    NSMutableDictionary *out = [@{@"matched": @(s != IO_OBJECT_NULL),
                                  @"match_errno": @(matchErrno), @"opens": opens} mutableCopy];
    if (!s) return out;

    io_name_t cls = {0};
    uint64_t rid = 0;
    out[@"class_kr"] = kr(IOObjectGetClass(s, cls));
    out[@"class"] = @(cls);
    out[@"id_kr"] = kr(IORegistryEntryGetRegistryEntryID(s, &rid));
    out[@"registryID"] = @(rid);
    NSMutableDictionary *properties = [NSMutableDictionary dictionary];
    for (NSString *key in @[@"IOClass", @"IOMatchCategory", @"CFBundleIdentifier",
                            @"MetalPluginName", @"MetalPluginClassName", @"IOGLBundleName"]) {
        id value = CFBridgingRelease(IORegistryEntryCreateCFProperty(
            s, (__bridge CFStringRef)key, kCFAllocatorDefault, 0));
        properties[key] = [value description] ?: NSNull.null;
    }
    out[@"properties"] = properties;
    for (NSNumber *type in types) {
        io_connect_t connection = IO_OBJECT_NULL;
        errno = 0;
        kern_return_t result = IOServiceOpen(s, mach_task_self(), type.unsignedIntValue, &connection);
        int saved = errno;
        NSMutableDictionary *entry = [@{@"kr": kr(result), @"errno": @(saved)} mutableCopy];
        if (result == KERN_SUCCESS) entry[@"close_kr"] = kr(IOServiceClose(connection));
        opens[type.stringValue] = entry;
    }
    IOObjectRelease(s);
    return out;
}

static NSDictionary *surface(void) {
    NSDictionary *props = @{(__bridge NSString *)kIOSurfaceWidth: @16,
                            (__bridge NSString *)kIOSurfaceHeight: @16,
                            (__bridge NSString *)kIOSurfaceBytesPerElement: @4};
    errno = 0;
    IOSurfaceRef ref = IOSurfaceCreate((__bridge CFDictionaryRef)props);
    int saved = errno;
    NSDictionary *out = @{@"created": @(ref != NULL), @"errno": @(saved),
                          @"id": ref ? @(IOSurfaceGetID(ref)) : NSNull.null};
    if (ref) CFRelease(ref);
    return out;
}

static NSArray *images(void) {
    NSMutableArray *paths = [NSMutableArray array];
    uint32_t count = _dyld_image_count();
    for (uint32_t i = 0; i < count; i++) {
        const char *path = _dyld_get_image_name(i);
        if (!path) continue;
        NSString *p = @(path);
        if ([p containsString:@"/GPUBundles/"] || [p containsString:@".bundle/Contents/MacOS/"])
            [paths addObject:p];
    }
    return paths;
}

static NSDictionary *metal(void) {
    NSArray *before = images();
    errno = 0;
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    int saved = errno;
    return @{@"name": device.name ?: NSNull.null, @"errno": @(saved),
             @"registryID": device ? @(device.registryID) : NSNull.null,
             @"before": before, @"after": images()};
}

static NSDictionary *mapping(void) {
    NSArray *before = images();
    errno = 0;
    int fd = open(driver, O_RDONLY);
    int readErrno = errno;
    if (fd >= 0) close(fd);
    dlerror();
    errno = 0;
    void *handle = dlopen(driver, RTLD_NOW | RTLD_LOCAL);
    int saved = errno;
    const char *error = dlerror();
    id message = error ? @(error) : NSNull.null;
    NSDictionary *out = @{@"path": @(driver), @"readable": @(fd >= 0), @"read_errno": @(readErrno),
                          @"loaded": @(handle != NULL), @"errno": @(saved), @"dlerror": message,
                          @"before": before, @"after": images()};
    if (handle) dlclose(handle);
    return out;
}

int main(int argc, const char *argv[]) {
    @autoreleasepool {
        if (argc > 2) return 64;
        NSString *mode = argc == 2 ? @(argv[1]) : nil;
        NSMutableDictionary *report = [NSMutableDictionary dictionary];
        if (!mode || [mode isEqual:@"io"]) {
            report[@"IOAccelerator"] = service(@"IOAccelerator", @[@0, @1, @2, @5, @6, @8]);
            report[@"IntelXe"] = service(@"IntelXe", @[@0]);
            report[@"IOSurfaceRoot"] = service(@"IOSurfaceRoot", @[@0]);
        }
        if (!mode || [mode isEqual:@"surface"]) report[@"surface"] = surface();
        if (!mode || [mode isEqual:@"metal"]) report[@"metal"] = metal();
        if (!mode || [mode isEqual:@"mapping"]) report[@"mapping"] = mapping();
        if (!report.count) return 64;
        NSData *data = [NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingSortedKeys error:nil];
        if (!data || fwrite(data.bytes, 1, data.length, stdout) != data.length) return 1;
        return puts("") < 0;
    }
}
