// SPDX-License-Identifier: MIT
@interface XeMTLSamplerState : _MTLSamplerState <MTLSamplerState, MTLSamplerStateSPI>
@property(nonatomic,strong) id<MTLDevice> mockDevice;
@property(nonatomic,copy) NSString *mockLabel;
@property BOOL linearMip, linear, reflectedOnly;
@property nm_sampler descriptor;
- (instancetype)initWithXeDevice:(id<MTLDevice>)dev descriptor:(MTLSamplerDescriptor *)d;
- (void)setDevice:(id<MTLDevice>)d;
- (void)setLabel:(NSString *)l;
@end
@implementation XeMTLSamplerState
- (instancetype)initWithXeDevice:(id<MTLDevice>)dev descriptor:(MTLSamplerDescriptor *)d {
    Class base=objc_getClass("_MTLDevice");
    if (dev && base && [dev isKindOfClass:base]) return [super initWithDevice:dev samplerDescriptor:d];
    if ((self=[super init])) { _mockDevice=dev; _mockLabel=[d.label copy]; }
    return self;
}
- (id<MTLDevice>)device { return _mockDevice ?: [super device]; }
- (NSString *)label { return _mockLabel ?: [super label]; }
- (void)setDevice:(id<MTLDevice>)d { _mockDevice=d; }
- (void)setLabel:(NSString *)l { _mockLabel=[l copy]; }
@end
static BOOL addressMode(MTLSamplerAddressMode m,enum nm_address *out) {
    switch (m) {
    case MTLSamplerAddressModeClampToEdge: *out=NM_CLAMP; break;
    case MTLSamplerAddressModeRepeat: *out=NM_REPEAT; break;
    case MTLSamplerAddressModeMirrorRepeat: *out=NM_MIRROR_REPEAT; break;
    case MTLSamplerAddressModeClampToBorderColor: *out=NM_BORDER; break;
    default: return NO;
    }
    return YES;
}
static id<MTLSamplerState> xeMakeSamplerOnDevice(id<MTLDevice> dev,MTLSamplerDescriptor *d) {
    nm_sampler desc={0};
    BOOL linear=d.minFilter==MTLSamplerMinMagFilterLinear;
    BOOL mip=d.mipFilter==MTLSamplerMipFilterLinear;
    if (!d || !d.normalizedCoordinates || d.lodMinClamp!=0 || d.maxAnisotropy!=1 ||
        d.minFilter!=d.magFilter || d.minFilter>MTLSamplerMinMagFilterLinear ||
        (mip ? (!linear || !(d.lodMaxClamp>=1)) : d.mipFilter!=MTLSamplerMipFilterNotMipmapped) ||
        d.compareFunction>MTLCompareFunctionAlways ||
        !addressMode(d.sAddressMode,&desc.x) || !addressMode(d.tAddressMode,&desc.y) ||
        !addressMode(d.rAddressMode,&desc.z)) return nil;
    desc.compare=(unsigned)d.compareFunction;
    switch (d.borderColor) {
    case MTLSamplerBorderColorOpaqueWhite: desc.border[0]=desc.border[1]=desc.border[2]=desc.border[3]=1; break;
    case MTLSamplerBorderColorOpaqueBlack: desc.border[3]=1; break;
    case MTLSamplerBorderColorTransparentBlack: break;
    default: return nil;
    }
    BOOL extended=desc.x || desc.y || desc.z || desc.compare;
    if (mip && extended) return nil;
    XeMTLSamplerState *s=[[XeMTLSamplerState alloc] initWithXeDevice:dev descriptor:d];
    if (!s) return nil;
    s.descriptor=desc;
    s.linear=linear;
    s.linearMip=mip;
    s.reflectedOnly=extended || (linear && !mip);
    return (id)s;
}
