// SPDX-License-Identifier: MIT
// Run the signed bundle's encoders. Replace only GPU memory allocation and
// the Family2 endpoint, never instantiate the system default device here.
#import <Metal/Metal.h>
#import <objc/runtime.h>
#include "../XeMTLDriver/Segment.h"
#include "../../native-metal/xe_submit/image_binding.h"
#include "../build/m1_air.inc"
#include <assert.h>

@interface ReplayBuffer : NSObject
@property(nonatomic,weak) id device;
@property(nonatomic,strong) NSMutableData *storage;
@property(nonatomic) uint64_t gpuAddress;
@property(nonatomic) unsigned resourceID;
@end
@implementation ReplayBuffer
- (void *)contents { return _storage.mutableBytes; }
- (NSUInteger)length { return _storage.length; }
@end
// On 25G342 the debug layer checks the texture implementation protocol
// before allowing a render-pass attachment to take a reference.
@protocol MTLTextureImplementation
- (NSString *)formattedDescription:(NSUInteger)indent;
@end
@interface ReplayTexture : ReplayBuffer <MTLTextureImplementation> @end
@implementation ReplayTexture
- (NSString *)formattedDescription:(NSUInteger)indent { return self.description; }
- (nm_image)image {
    return (nm_image){.memory={self.gpuAddress,self.length},.width=256,.height=256,.pitch=1024,.format=NM_BGRA8};
}
- (MTLPixelFormat)pixelFormat { return MTLPixelFormatBGRA8Unorm; }
- (unsigned)pixelBytes { return 4; }
@end
@interface Replay : NSObject
@property(nonatomic) unsigned next,step;
@property(nonatomic) FILE *output;
@property(nonatomic,strong) ReplayBuffer *previous;
@property(nonatomic) unsigned engine;
@end
@implementation Replay
- (id)device { return self; }
- (BOOL)retainedReferences { return YES; }
- (id)allocate:(Class)cls length:(NSUInteger)n {
    ReplayBuffer *b=[cls new];
    b.device=self;
    b.resourceID=++_next;
    b.gpuAddress=0x123410000000ull+0x100000ull*b.resourceID;
    b.storage=[NSMutableData dataWithLength:n];
    return b;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)n options:(MTLResourceOptions)o {
    return [self allocate:ReplayBuffer.class length:n];
}
- (id)dependencyForEngine:(unsigned)engine { return engine!=_engine ? _previous:nil; }
- (void)submitArena:(ReplayBuffer *)b exec:(XeBatchExec)cmd reads:(NSArray *)reads writes:(NSArray *)writes {
    if (_step>=7) {
        // Additional draws are local checks, outside the seven-command kernel fixture.
        const uint32_t *words=b.contents;
        assert(cmd.batchBytes<=4096 && xeBatchRange(&cmd,b.gpuAddress,b.length));
        assert(_previous.gpuAddress!=b.gpuAddress);
        BOOL found=NO;
        for (unsigned j=0;j+10<cmd.batchBytes/4;j++) {
            if (cmd.engine==1 && words[j]>>16==0x7208) {
                unsigned dim=_step==7 ? 8 : _step==8 ? 4 : 0;
                if (dim) {
                    unsigned z=dim==8 ? 1:4;
                    assert(words[j+6]==((dim-1)|((dim-1)<<10)|((z-1)<<20)));
                    assert(words[j+7]==dim && words[j+8]==dim && words[j+9]==z);
                }
                const uint32_t *grid=words+0x5300/4;
                if (_step==9 || _step==10) {
                    assert(words[j+7]==2 && grid[4]==(_step==9 ? 65:127));
                    assert(grid[5]==1 && grid[6]==1);
                } else if (_step>10) assert(grid[4]==(_step%4==1 ? 32:64));
                assert(writes.count==3);
                found=YES;
            } else if (cmd.engine==0 && words[j]==0x7b000005) {
                assert(words[j+3]==3);
                found=YES;
            }
        }
        assert(found);
        _previous=b; _engine=cmd.engine; _step++;
        return;
    }
    unsigned engines[]={2,2,1,1,2,0,0};
    assert(_step<7 && cmd.engine==engines[_step] && cmd.batchResourceID==b.resourceID && cmd.bytes==24);
    assert(xeBatchRange(&cmd,b.gpuAddress,b.length) && cmd.batchBytes<=4096 && !cmd.batchOffset);
    const uint32_t *w=b.contents;
    unsigned count=cmd.batchBytes/4;
    assert(count>8 && w[count-1]==XeMIEnd);
    BOOL wait=_previous && cmd.engine!=_engine;
    if (wait) {
        assert([reads containsObject:_previous] && (w[0]>>23)==28);
        assert((w[2]|((uint64_t)w[3]<<32))==_previous.gpuAddress+0x6000);
    }
    const uint32_t *p=w+(wait ? 4:0);
    if (cmd.engine==2) {
        assert(((p[0]>>22)&127)==(_step==0 ? 65:68) && (w[count-6]>>23)==38);
        assert(writes.count && (_step || reads.count));
        ReplayBuffer *dst=writes[0];
        assert((p[4]|((uint64_t)p[5]<<32))==dst.gpuAddress);
    } else {
        BOOL work=NO,sba=NO;
        for (unsigned j=0;j<count;j++) {
            if ((w[j]>>16)==0x6101) sba=YES;
            if ((w[j]>>16)==(cmd.engine ? 0x7208:0x7b00)) work=YES;
        }
        assert(work && sba && w[count-7]>>16==0x7a00);
        if (cmd.engine) {
            assert(writes.count==3);
            for (unsigned i=0;i<3;i++) assert(((const uint64_t *)b.contents)[0x5200/8+i]==[writes[i] gpuAddress]);
        }
    }
    if (_step==3 || _step==6) assert(b.gpuAddress!=_previous.gpuAddress);
    assert(fwrite(&cmd,sizeof(cmd),1,_output)==1 && fwrite(w,cmd.batchBytes,1,_output)==1);
    _previous=b; _engine=cmd.engine; _step++;
}
- (id)encoder:(NSString *)name {
    id e=[NSClassFromString([@"XeMTLNative" stringByAppendingString:name]) new];
    id pass=[NSClassFromString(@"XeLivePass") new];
    [pass setValue:self forKey:@"cb"];
    [e setValue:pass forKey:@"pass"];
    assert(e && pass);
    return e;
}
@end
@protocol ReplayRender
- (void)attachments:(MTLRenderPassDescriptor *)pass;
@end
static id<MTLLibrary> load(id<MTLDevice> dev,const unsigned char *src,size_t count) {
    dispatch_data_t data=dispatch_data_create(src,count,NULL,DISPATCH_DATA_DESTRUCTOR_DEFAULT);
    return [dev newLibraryWithData:data error:NULL];
}
// Exercise the signed bundle's factories and encoder bind paths together.
static void checkFactories(Replay *sink, id<MTLFunction> fn, MTLRenderPipelineDescriptor *d) {
    id<MTLDevice> dev=(id)sink;
    id<MTLComputeCommandEncoder> compute=[sink encoder:@"ComputeEncoder"];
    id<MTLRenderCommandEncoder,ReplayRender> render=[sink encoder:@"RenderEncoder"];
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=[sink allocate:ReplayTexture.class length:262144];
    pass.colorAttachments[0].loadAction=MTLLoadActionLoad;
    [render attachments:pass];
    MTLComputePipelineDescriptor *cd=[MTLComputePipelineDescriptor new];
    cd.computeFunction=fn;
    NSError *error=nil;
    id<MTLComputePipelineState> cs=[dev newComputePipelineStateWithDescriptor:cd options:0 reflection:NULL error:&error];
    assert(cs.device==dev && !error);
    [compute setComputePipelineState:cs];
    id<MTLRenderPipelineState> ps=[dev newRenderPipelineStateWithDescriptor:d options:0 reflection:NULL error:&error];
    assert(ps.device==dev && !error);
    [render setRenderPipelineState:ps];
    dispatch_semaphore_t done=dispatch_semaphore_create(0);
    __block id<MTLComputePipelineState> asyncCS;
    __block id<MTLRenderPipelineState> asyncPS;
    [dev newComputePipelineStateWithFunction:fn completionHandler:^(id<MTLComputePipelineState> p,NSError *e) {
        assert(p.device==dev && !e); asyncCS=p; dispatch_semaphore_signal(done);
    }];
    MTLRenderPipelineDescriptor *snapshot=[d copy];
    [dev newRenderPipelineStateWithDescriptor:snapshot completionHandler:^(id<MTLRenderPipelineState> p,NSError *e) {
        assert(p.device==dev && !e); asyncPS=p; dispatch_semaphore_signal(done);
    }];
    snapshot.fragmentFunction=nil;
    for (unsigned i=0;i<2;i++) assert(!dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC)));
    assert(asyncCS && asyncPS);
    [compute setComputePipelineState:asyncCS];
    [render setRenderPipelineState:asyncPS];
    assert(![dev newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionFailOnBinaryArchiveMiss reflection:NULL error:&error]);
    assert(error);
    error=nil;
    id<MTLDevice> other=(id)[Replay new];
    assert(![other newComputePipelineStateWithFunction:fn error:&error] && error);
    assert(![dev supportsFamily:MTLGPUFamilyMac2] && ![dev supportsTextureSampleCount:4]);
    MTLDepthStencilDescriptor *z=[MTLDepthStencilDescriptor new];
    z.depthCompareFunction=MTLCompareFunctionLess;
    z.depthWriteEnabled=NO;
    id<MTLDepthStencilState> state=[dev newDepthStencilStateWithDescriptor:z];
    assert(state && state.device==dev);
    [render setDepthStencilState:state];
    [render setDepthStencilState:nil];
    [dev newComputePipelineStateWithFunction:d.vertexFunction completionHandler:^(id<MTLComputePipelineState> p,NSError *e) {
        assert(!p && e); dispatch_semaphore_signal(done);
    }];
    assert(!dispatch_semaphore_wait(done,dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_SEC)));
    puts("Pipeline contracts: descriptor, async, error, archive miss, device ownership and read-only depth passed");
}
int main(int argc,char **argv) {
    @autoreleasepool {
        assert(argc==3);
        NSBundle *bundle=[NSBundle bundleWithPath:@(argv[1])];
        assert([bundle load] && bundle.principalClass);
        // Install the bundle's actual PSO factories on the in-memory allocator.
        for (NSString *name in @[@"newLibraryWithData:error:",@"newComputePipelineStateWithFunction:error:",@"newRenderPipelineStateWithDescriptor:error:",
            @"newComputePipelineStateWithDescriptor:options:reflection:error:", @"newRenderPipelineStateWithDescriptor:options:reflection:error:",
            @"newComputePipelineStateWithFunction:completionHandler:", @"newRenderPipelineStateWithDescriptor:completionHandler:",
            @"supportsFamily:", @"supportsTextureSampleCount:", @"newDepthStencilStateWithDescriptor:", @"maxThreadsPerThreadgroup"]) {
            SEL sel=NSSelectorFromString(name);
            Method m=class_getInstanceMethod(bundle.principalClass,sel);
            assert(m && class_addMethod(Replay.class,sel,method_getImplementation(m),method_getTypeEncoding(m)));
        }
        Replay *sink=[Replay new];
        sink.output=fopen(argv[2],"wb"); assert(sink.output);
        id<MTLDevice> dev=(id)sink;
        id<MTLBuffer> buffers[3];
        for (unsigned i=0;i<3;i++) buffers[i]=[dev newBufferWithLength:262144 options:0];
        id<MTLBlitCommandEncoder> blit=[sink encoder:@"BlitEncoder"];
        [blit copyFromBuffer:buffers[0] sourceOffset:0 toBuffer:buffers[1] destinationOffset:0 size:262144];
        [blit fillBuffer:buffers[2] range:NSMakeRange(0,16384) value:0x5a];
        id<MTLLibrary> lib=load(dev,m1_vector,sizeof(m1_vector));
        id<MTLFunction> fn=[lib newFunctionWithName:@"vec_add"];
        id<MTLComputePipelineState> cs=[dev newComputePipelineStateWithFunction:fn error:NULL];
        assert(cs.device==dev);
        id<MTLComputeCommandEncoder> compute=[sink encoder:@"ComputeEncoder"];
        [compute setComputePipelineState:cs];
        for (unsigned i=0;i<3;i++) [compute setBuffer:buffers[i] offset:0 atIndex:i];
        [compute dispatchThreads:MTLSizeMake(4096,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [compute dispatchThreadgroups:MTLSizeMake(128,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
        lib=load(dev,m1_triangle,sizeof(m1_triangle));
        MTLRenderPipelineDescriptor *d=[MTLRenderPipelineDescriptor new];
        d.vertexFunction=[lib newFunctionWithName:@"tri_vs"];
        d.fragmentFunction=[lib newFunctionWithName:@"tri_fs"];
        d.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
        id<MTLRenderPipelineState> ps=[dev newRenderPipelineStateWithDescriptor:d error:NULL];
        assert(ps.device==dev);
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=[sink allocate:ReplayTexture.class length:262144];
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        id<MTLRenderCommandEncoder,ReplayRender> render=[sink encoder:@"RenderEncoder"];
        [render attachments:pass];
        [render setRenderPipelineState:ps];
        [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [render drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3 indexType:MTLIndexTypeUInt16 indexBuffer:buffers[0] indexBufferOffset:8];
        assert(sink.step==7 && !fclose(sink.output));
        checkFactories(sink,fn,d);
        assert(cs.maxTotalThreadsPerThreadgroup==64);
        [compute dispatchThreads:MTLSizeMake(64,64,1) threadsPerThreadgroup:MTLSizeMake(8,8,1)];
        [compute dispatchThreads:MTLSizeMake(16,16,16) threadsPerThreadgroup:MTLSizeMake(4,4,4)];
        [compute dispatchThreads:MTLSizeMake(65,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        [compute dispatchThreads:MTLSizeMake(127,1,1) threadsPerThreadgroup:MTLSizeMake(64,1,1)];
        NSString *counter=@"pass.program.compilationCount";
        for (unsigned i=0;i<1000;i++) @autoreleasepool {
            [compute setBuffer:buffers[1] offset:0 atIndex:0];
            [compute setBuffer:buffers[0] offset:0 atIndex:0];
            [compute dispatchThreadgroups:MTLSizeMake(1,1,1) threadsPerThreadgroup:MTLSizeMake(i%2 ? 32:64,1,1)];
            [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:3 vertexCount:3];
        }
        assert(sink.step==2011);
        assert([[(id)compute valueForKeyPath:counter] unsignedIntegerValue]==5);
        assert([[(id)render valueForKeyPath:counter] unsignedIntegerValue]==1);
        puts("Pipeline contracts: 1000 warm draws + dispatches, 0 recompiles, 65/64 and 127/64 tails, 2D/3D and vertexStart passed");
        puts("XeMTLNative encoders: 7 Gen125 batches, dynamic VA, GPU dependencies and XeBatchExec verified");
    }
}
