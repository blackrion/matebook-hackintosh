// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <sys/sysctl.h>
#import <Metal/Metal.h>

@protocol XeOfflineInit
+ (instancetype)deviceWithAcceleratorPort:(unsigned int)port;
@end

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "Failed: %s\n", #test); return 1; } } while (0)

static int checkProtocol(Class cls, Protocol *protocol) {
    unsigned count = 0;
    struct objc_method_description *methods = protocol_copyMethodDescriptionList(protocol, YES, YES, &count);
    for (unsigned i = 0; i < count; ++i) {
        Method m = class_getInstanceMethod(cls, methods[i].name);
        if (!m || strcmp(method_getTypeEncoding(m), methods[i].types)) {
            fprintf(stderr, "%s %s expected %s, got %s\n", class_getName(cls),
                    sel_getName(methods[i].name), methods[i].types, m ? method_getTypeEncoding(m) : "absent");
            free(methods);
            return 1;
        }
    }
    free(methods);
    Protocol *__unsafe_unretained *parents = protocol_copyProtocolList(protocol, &count);
    for (unsigned i = 0; i < count; ++i) {
        if (checkProtocol(cls, parents[i])) {
            free(parents);
            return 1;
        }
    }
    free(parents);
    return 0;
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc != 3 || !argv[1][0] || argv[1][0] != '/') return 64;
        char build[64];
        size_t size = sizeof(build);
        CHECK(sysctlbyname("kern.osversion", build, &size, NULL, 0) == 0);
        if (strcmp(build, "25G342") || strcmp(argv[2], build)) return 65;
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
        CHECK(class_getClassMethod(xe, @selector(deviceWithAcceleratorPort:)));
        CHECK([(Class<XeOfflineInit>)xe deviceWithAcceleratorPort:MACH_PORT_NULL] == nil);
        CHECK([(Class<XeOfflineInit>)xe deviceWithAcceleratorPort:MACH_PORT_DEAD] == nil);
        CHECK([xe alloc] == nil);
        NSDictionary *chains = @{
            @"MTLCommandQueue": @[@"MTLIOAccelCommandQueue", @712, @"_MTLCommandQueue", @"_MTLObjectWithLabel"],
            @"MTLCommandBuffer": @[@"MTLIOAccelCommandBuffer", @768, @"_MTLCommandBuffer", @"_MTLObjectWithLabel"],
            @"MTLBuffer": @[@"MTLIOAccelBuffer", @376, @"MTLIOAccelResource", @"_MTLResource", @"_MTLAllocation", @"_MTLObjectWithLabel"],
            @"MTLTexture": @[@"MTLIOAccelTexture", @536, @"MTLIOAccelResource", @"_MTLResource", @"_MTLAllocation", @"_MTLObjectWithLabel"],
            @"MTLLibrary": @[@"_MTLLibrary", @64, @"_MTLObjectWithLabel"],
            @"MTLFunction": @[@"_MTLFunction", @208, @"_MTLObjectWithLabel"],
            @"MTLComputePipelineState": @[@"_MTLComputePipelineState", @128, @"_MTLAllocation", @"_MTLObjectWithLabel"],
            @"MTLRenderPipelineState": @[@"_MTLRenderPipelineState", @328, @"_MTLAllocation", @"_MTLObjectWithLabel"]
        };
        for (NSString *api in chains) {
            NSArray *chain = chains[api];
            Class cls = NSClassFromString([@"Xe" stringByAppendingString:api]);
            Protocol *protocol = NSProtocolFromString(api);
            CHECK(cls && protocol && [NSBundle bundleForClass:cls] == bundle);
            CHECK(class_conformsToProtocol(cls, protocol));
            CHECK(class_getInstanceSize(cls) == [chain[1] unsignedIntegerValue]);
            Class cursor = class_getSuperclass(cls);
            CHECK(class_getInstanceSize(cursor) == class_getInstanceSize(cls));
            for (id item in chain) {
                if (![item isKindOfClass:NSString.class]) continue;
                CHECK(cursor && cursor == NSClassFromString(item));
                cursor = class_getSuperclass(cursor);
            }
            CHECK(cursor == NSObject.class);
            CHECK(checkProtocol(cls, protocol) == 0);
            printf("%s: DSC hierarchy, size and required instance selectors verified\n", class_getName(cls));
        }
        puts("DSC IOAccelerator symbols, XeMTLDevice, 5 overrides and null port rejection verified");
    }
    return 0;
}
