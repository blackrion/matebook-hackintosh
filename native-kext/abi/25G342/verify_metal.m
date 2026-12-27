// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "Failed: %s\n", #test); return 1; } } while (0)

int main(int argc, const char **argv) {
    @autoreleasepool {
        CHECK(argc == 2);
        void *io = dlopen("/System/Library/PrivateFrameworks/IOAccelerator.framework/IOAccelerator",
                          RTLD_NOW | RTLD_LOCAL);
        CHECK(io && dlsym(io, "IOAccelDeviceCreateWithAPIProperty"));
        CHECK(dlsym(io, "IOAccelSharedCreate") && dlsym(io, "IOAccelCommandQueueCreateWithQoS"));
        NSBundle *bundle = [NSBundle bundleWithPath:@(argv[1])];
        CHECK([bundle load]);
        Class xe = bundle.principalClass;
        Class base = objc_getClass("MTLIOAccelDevice");
        Class root = objc_getClass("_MTLDevice");
        CHECK(xe && xe == objc_getClass("XeMTLDevice") && class_getSuperclass(xe) == base);
        CHECK(base && root && class_getSuperclass(base) == root && class_getSuperclass(root) == NSObject.class);
        CHECK(class_getInstanceSize(root) == 712 && class_getInstanceSize(base) == 54424);
        CHECK(class_getInstanceSize(xe) == class_getInstanceSize(base));
        NSDictionary *types = @{@"initWithAcceleratorPort:": @"@20@0:8I16",
                                @"name": @"@16@0:8", @"registryID": @"Q16@0:8",
                                @"newCommandQueue": @"@16@0:8", @"newFence": @"@16@0:8"};
        for (NSString *selector in types) {
            SEL sel = NSSelectorFromString(selector);
            Method inherited = class_getInstanceMethod(base, sel);
            Method local = class_getInstanceMethod(xe, sel);
            CHECK(inherited && local && local != inherited);
            CHECK(!strcmp(method_getTypeEncoding(inherited), [types[selector] UTF8String]));
            CHECK(!strcmp(method_getTypeEncoding(local), method_getTypeEncoding(inherited)));
        }
        puts("DSC IOAccelerator symbols, Metal hierarchy, instance sizes and 5 overrides verified");
    }
    return 0;
}
