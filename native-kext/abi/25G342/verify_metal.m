// SPDX-License-Identifier: MIT
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <sys/sysctl.h>
#import "../../XeMTLDriver/Offline.h"
#import <CommonCrypto/CommonDigest.h>
#include "../../../native-metal/air/air_bc.h"

@protocol XeOfflineInit
- (instancetype)initWithAcceleratorPort:(unsigned int)port;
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

static int checkISA(id<XeISA> state, MTLFunctionType stage, NSUInteger bytes, NSUInteger width) {
    NSData *code = [state xeCode:stage], *hash = [state xeHash:stage];
    printf("7D55 %s stage=%lu bytes=%lu SIMD%lu SHA256=", object_getClassName(state),
           stage, code.length, [state xeWidth:stage]);
    for (NSUInteger i = 0; i < hash.length; ++i) printf("%02x", ((const uint8_t *)hash.bytes)[i]);
    puts("");
    CHECK(code.length && code.length == bytes && [state xeWidth:stage] == width);
    unsigned char expected[32];
    CC_SHA256(code.bytes, (CC_LONG)code.length, expected);
    CHECK(hash.length == sizeof(expected) && !memcmp(hash.bytes, expected, sizeof(expected)));
    CHECK(code == [state xeCode:stage]);
    return 0;
}

static int compileFixtures(Class<XeCompiler> device) {
    for (NSArray *fixture in @[@[@"vec_add", @"vec_add"], @[@"tri_render", @"tri_vs", @"tri_fs"],
                               @[@"tex_blend", @"tex_vs", @"tex_fs"], @[@"compositor", @"composite_vs", @"composite_fs"]]) {
        @autoreleasepool {
            NSString *file = [NSString stringWithFormat:@"build/%@.metallib", fixture[0]];
            NSData *data = [NSData dataWithContentsOfFile:file];
            CHECK(data.length > 88);
            dispatch_data_t blob = dispatch_data_create(data.bytes, data.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            NSError *error = nil;
            for (NSNumber *cut in @[@0, @87, @(data.length - 1)]) {
                dispatch_data_t bad = dispatch_data_create_subrange(blob, 0, cut.unsignedIntegerValue);
                error = nil;
                CHECK(![device xeNewLibraryWithData:bad error:&error] && [error.domain isEqual:MTLLibraryErrorDomain]);
            }
            NSMutableData *broken = [data mutableCopy];
            ((uint8_t *)broken.mutableBytes)[data.length - 32] ^= 1;
            dispatch_data_t corrupt = dispatch_data_create(broken.bytes, broken.length, NULL, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
            error = nil;
            CHECK(![device xeNewLibraryWithData:corrupt error:&error] && error);
            error = nil;
            id<MTLLibrary> lib = [device xeNewLibraryWithData:blob error:&error];
            if (!lib) NSLog(@"%@ %@", file, error);
            CHECK(lib && !error && lib.functionNames.count == fixture.count - 1);
            CHECK(![lib newFunctionWithName:@"missing"]);
            id<MTLFunction> fn = [lib newFunctionWithName:fixture[1]];
            CHECK([fn.name isEqual:fixture[1]]);
            printf("%s\n", file.UTF8String);
            if (fixture.count == 2) {
                CHECK(fn.functionType == MTLFunctionTypeKernel);
                id<MTLComputePipelineState> cs = [device xeNewComputePipelineStateWithFunction:fn error:&error];
                CHECK(cs && !error && cs.threadExecutionWidth == 16);
                CHECK(!checkISA((id)cs, MTLFunctionTypeKernel, 512, 16));
            } else {
                MTLRenderPipelineDescriptor *desc = [MTLRenderPipelineDescriptor new];
                desc.vertexFunction = fn;
                desc.fragmentFunction = [lib newFunctionWithName:fixture[2]];
                desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
                CHECK(fn.functionType == MTLFunctionTypeVertex && desc.fragmentFunction.functionType == MTLFunctionTypeFragment);
                id<MTLRenderPipelineState> ps = [device xeNewRenderPipelineStateWithDescriptor:desc error:&error];
                CHECK(ps && !error);
                BOOL tri = [fixture[0] isEqual:@"tri_render"];
                BOOL tex = [fixture[0] isEqual:@"tex_blend"];
                CHECK(!checkISA((id)ps, MTLFunctionTypeVertex, tri ? 224 : tex ? 320 : 464, 8));
                CHECK(!checkISA((id)ps, MTLFunctionTypeFragment, tri ? 336 : tex ? 640 : 1328, 16));
                CHECK(![device xeNewComputePipelineStateWithFunction:fn error:&error] && error);
                desc.fragmentFunction = nil;
                error = nil;
                CHECK(![device xeNewRenderPipelineStateWithDescriptor:desc error:&error] && error);
            }
        }
    }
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
                                @"newLibraryWithData:error:": @"@32@0:8@16^@24",
                                @"newComputePipelineStateWithFunction:error:": @"@32@0:8@16^@24",
                                @"newRenderPipelineStateWithDescriptor:error:": @"@32@0:8@16^@24",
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
        // Syntactically valid send right. The offline factory must refuse
        // allocation before attempting any transport or superclass init.
        CHECK([(Class<XeOfflineInit>)xe deviceWithAcceleratorPort:mach_task_self()] == nil);
        CHECK(setenv("XE_MTL_LIVE","01",1)==0 && [xe alloc]==nil);
        CHECK(setenv("XE_MTL_LIVE","1",1)==0);
        id<XeOfflineInit> raw=[xe alloc];
        CHECK(raw && ![raw initWithAcceleratorPort:MACH_PORT_NULL]);
        CHECK(![(id<XeOfflineInit>)[xe alloc] initWithAcceleratorPort:MACH_PORT_DEAD]);
        CHECK(![(Class<XeOfflineInit>)xe deviceWithAcceleratorPort:mach_task_self()]);
        CHECK(unsetenv("XE_MTL_LIVE")==0 && ![xe alloc]);
        CHECK(dlsym(io,"IOAccelResourceListAddResource") && dlsym(io,"IOAccelResourceGetGPUVirtualAddress"));
        // Exercise the actual DSC list code without opening a user client.
        // Equal low bytes share an 88-byte group, duplicate flags are ORed.
        uint64_t list[128]={},groups[128]={};
        void (*initList)(void *,void *,size_t,uint64_t,unsigned,void *,void *)=dlsym(io,"IOAccelResourceListInit");
        unsigned (*add)(void *,const void *,unsigned)=dlsym(io,"IOAccelResourceListAddResource");
        CHECK(initList && add);
        initList(list,groups,sizeof(groups),1ull<<30,0,NULL,NULL);
        uint64_t record[]={0,4096,13};
        CHECK(add(list,record,0)==0 && add(list,record,1)==0);
        record[2]=269;
        CHECK(add(list,record,0)==1 && groups[0]==(13ull|(269ull<<32)) && groups[3]==4096);
        CHECK((groups[9]&0xffff)==1 && (groups[10]>>48)==2);
        Class res=NSClassFromString(@"MTLIOAccelResource");
        Ivar info=class_getInstanceVariable(res,"_res");
        CHECK(info && ivar_getOffset(info)==32);
        NSDictionary *native=@{@"CommandQueue":@"CommandQueue",@"CommandBuffer":@"CommandBuffer",
            @"Buffer":@"Buffer",@"Texture":@"Texture",@"BlitEncoder":@"BlitCommandEncoder",
            @"ComputeEncoder":@"ComputeCommandEncoder",@"RenderEncoder":@"RenderCommandEncoder"};
        for (NSString *name in native) {
            Class child=NSClassFromString([@"XeMTLNative" stringByAppendingString:name]);
            Class parent=NSClassFromString([@"MTLIOAccel" stringByAppendingString:native[name]]);
            Protocol *api=NSProtocolFromString([@"MTL" stringByAppendingString:native[name]]);
            CHECK(child && parent && api && class_getSuperclass(child)==parent && [NSBundle bundleForClass:child]==bundle);
            CHECK(class_conformsToProtocol(child,api));
            unsigned count=0,checked=0;
            Method *methods=class_copyMethodList(child,&count);
            for (unsigned i=0;i<count;i++) {
                SEL sel=method_getName(methods[i]);
                const char *expected=protocol_getMethodDescription(api,sel,YES,YES).types;
                Method inherited=class_getInstanceMethod(parent,sel);
                if (!expected && inherited) expected=method_getTypeEncoding(inherited);
                if (!expected) continue;
                CHECK(!strcmp(expected,method_getTypeEncoding(methods[i])));
                checked++;
            }
            free(methods);
            CHECK(checked);
            printf("%s %u DSC/protocol encodings verified\n",class_getName(child),checked);
        }
        NSDictionary *privateTypes=@{@"resourceID":@"I16@0:8",@"gpuAddress":@"Q16@0:8",@"beginSegment:":@"v24@0:8^v16",
            @"getCurrentKernelCommandBufferPointer:end:":@"v32@0:8^^v16^^v24",@"setCurrentKernelCommandBufferPointer:":@"v24@0:8^v16",
            @"endCurrentSegment":@"v16@0:8",@"initWithQueue:retainedReferences:":@"@28@0:8@16c24"};
        for (NSString *name in privateTypes) {
            SEL sel=NSSelectorFromString(name);
            Method method=class_getInstanceMethod(res,sel) ?: class_getInstanceMethod(NSClassFromString(@"MTLIOAccelCommandBuffer"),sel);
            CHECK(method && !strcmp(method_getTypeEncoding(method),[privateTypes[name] UTF8String]));
        }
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
            NSString *prefix = [chain[0] hasPrefix:@"MTLIOAccel"] ? @"XeABI" : @"Xe";
            Class cls = NSClassFromString([prefix stringByAppendingString:api]);
            Protocol *protocol = NSProtocolFromString(api);
            CHECK(cls && protocol && [NSBundle bundleForClass:cls] == bundle);
            CHECK(class_conformsToProtocol(cls, protocol));
            NSDictionary *extra = @{@"MTLLibrary": @32, @"MTLFunction": @(sizeof(nm_air_module_t)+24+sizeof(nm_specialization)),
                                    @"MTLComputePipelineState": @56, @"MTLRenderPipelineState": @192};
            if ([api isEqual:@"MTLRenderPipelineState"]) {
                // Four 16-byte blend records followed by four 64-bit pixel formats.
                Ivar targets=class_getInstanceVariable(cls,"_targets");
                Ivar formats=class_getInstanceVariable(cls,"_formats");
                CHECK(targets && formats && ivar_getOffset(targets)==360 && ivar_getOffset(formats)==424);
            }
            CHECK(class_getInstanceSize(cls) == [chain[1] unsignedIntegerValue] + [extra[api] unsignedIntegerValue]);
            Class cursor = class_getSuperclass(cls);
            CHECK(class_getInstanceSize(cursor) == [chain[1] unsignedIntegerValue]);
            for (id item in chain) {
                if (![item isKindOfClass:NSString.class]) continue;
                CHECK(cursor && cursor == NSClassFromString(item));
                cursor = class_getSuperclass(cursor);
            }
            CHECK(cursor == NSObject.class);
            CHECK(checkProtocol(cls, protocol) == 0);
            printf("%s: DSC hierarchy, size and required instance selectors verified\n", class_getName(cls));
        }
        // Check the actual prototype selectors against Metal as well as the DSC probes above.
        Protocol *textureImpl = NSProtocolFromString(@"MTLTextureImplementation");
        Class texture = NSClassFromString(@"XeMTLTexture");
        CHECK(textureImpl && texture && class_conformsToProtocol(texture, textureImpl));
        SEL formatted = NSSelectorFromString(@"formattedDescription:");
        Method description = class_getInstanceMethod(texture, formatted);
        struct objc_method_description spec = protocol_getMethodDescription(textureImpl, formatted, YES, YES);
        CHECK(description && spec.types && !strcmp(spec.types, "@24@0:8Q16") &&
              !strcmp(spec.types, method_getTypeEncoding(description)));
        NSDictionary *subset = @{
            @"MTLDevice": @[@"supportsTextureSampleCount:", @"newSamplerStateWithDescriptor:", @"newTextureWithDescriptor:", @"newBufferWithLength:options:", @"newTextureWithDescriptor:iosurface:plane:",
                            @"newCommandQueue", @"newLibraryWithData:error:", @"newFence",
                            @"newComputePipelineStateWithFunction:completionHandler:",
                            @"newRenderPipelineStateWithDescriptor:completionHandler:",
                            @"newComputePipelineStateWithFunction:error:", @"newRenderPipelineStateWithDescriptor:error:"],
            @"MTLCommandQueue": @[@"commandBuffer"],
            @"MTLCommandBuffer": @[@"blitCommandEncoder", @"computeCommandEncoder", @"renderCommandEncoderWithDescriptor:",
                                   @"commit", @"waitUntilCompleted", @"status", @"error"],
            @"MTLArgumentEncoder": @[@"setArgumentBuffer:offset:", @"setBuffer:offset:atIndex:", @"constantDataAtIndex:", @"encodedLength", @"alignment"],
            @"MTLBuffer": @[@"contents", @"length"],
            @"MTLTexture": @[@"sampleCount", @"textureType", @"iosurface", @"pixelFormat", @"width", @"height"],
            @"MTLComputeCommandEncoder": @[@"setComputePipelineState:", @"setBuffer:offset:atIndex:", @"setVisibleFunctionTable:atBufferIndex:",
                                            @"dispatchThreadgroups:threadsPerThreadgroup:"],
            @"MTLRenderCommandEncoder": @[@"updateFence:afterStages:", @"waitForFence:beforeStages:",
                @"setCullMode:", @"setFrontFacingWinding:", @"setVertexBytes:length:atIndex:", @"setFragmentBytes:length:atIndex:", @"setFragmentTexture:atIndex:", @"setFragmentSamplerState:atIndex:", @"setRenderPipelineState:", @"drawPrimitives:vertexStart:vertexCount:"]
        };
        for (NSString *api in subset) {
            Class cls = NSClassFromString([api isEqual:@"MTLDevice"] ? @"XePrototypeDevice" :
                                          [@"Xe" stringByAppendingString:api]);
            Protocol *proto = NSProtocolFromString(api);
            CHECK(cls && proto && [NSBundle bundleForClass:cls] == bundle);
            for (NSString *name in subset[api]) {
                SEL sel = NSSelectorFromString(name);
                Method method = class_getInstanceMethod(cls, sel);
                struct objc_method_description desc = protocol_getMethodDescription(proto, sel, YES, YES);
                CHECK(method && desc.types && !strcmp(desc.types, method_getTypeEncoding(method)));
            }
            if ([api hasSuffix:@"CommandEncoder"]) CHECK(class_getInstanceMethod(cls, @selector(endEncoding)));
        }
        CHECK(!compileFixtures(xe));
        puts("DSC IOAccelerator symbols, XeMTLDevice, 8 overrides and null port rejection verified");
    }
    return 0;
}
