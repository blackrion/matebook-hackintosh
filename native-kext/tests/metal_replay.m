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
@interface ReplayTexture : ReplayBuffer @end
@implementation ReplayTexture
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
int main(int argc,char **argv) {
    @autoreleasepool {
        assert(argc==3);
        NSBundle *bundle=[NSBundle bundleWithPath:@(argv[1])];
        assert([bundle load] && bundle.principalClass);
        // Install the bundle's actual PSO factories on the in-memory allocator.
        for (NSString *name in @[@"newLibraryWithData:error:",@"newComputePipelineStateWithFunction:error:",@"newRenderPipelineStateWithDescriptor:error:"]) {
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
        id<MTLComputePipelineState> cs=[dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"vec_add"] error:NULL];
        assert(cs);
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
        assert(ps);
        MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
        pass.colorAttachments[0].texture=[sink allocate:ReplayTexture.class length:262144];
        pass.colorAttachments[0].loadAction=MTLLoadActionClear;
        id<MTLRenderCommandEncoder,ReplayRender> render=[sink encoder:@"RenderEncoder"];
        [render attachments:pass];
        [render setRenderPipelineState:ps];
        [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [render drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3 indexType:MTLIndexTypeUInt16 indexBuffer:buffers[0] indexBufferOffset:8];
        assert(sink.step==7 && !fclose(sink.output));
        puts("XeMTLNative encoders: 7 Gen125 batches, dynamic VA, GPU dependencies and XeBatchExec verified");
    }
}
