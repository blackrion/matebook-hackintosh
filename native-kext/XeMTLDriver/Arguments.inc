// SPDX-License-Identifier: MIT
// The prototype has a private PPGTT per dispatch. Slots have deterministic
// addresses, and useResource supplies the corresponding residency declarations.
@interface XeMTLArgumentEncoder : NSObject
@property XeMTLBuffer *record;
@property NSUInteger offset;
@end
@implementation XeMTLArgumentEncoder
- (NSUInteger)alignment { return 8; }
- (NSUInteger)encodedLength { return 24; }
- (void)setArgumentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o {
    _record=nil;
    if (![b isMemberOfClass:XeMTLBuffer.class] || o%8 || o>b.length || b.length-o<24) return;
    _record=(id)b;
    _offset=o;
    if (_record.argOffset!=o) {
        _record.argSource=nil;
        _record.argDestination=nil;
        _record.argOffset=o;
    }
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {
    if (!_record || i>1) return;
    uint64_t va=[b isMemberOfClass:XeMTLBuffer.class] && !(o%4) && o<b.length ? argumentVA(i)+o : 0;
    if (i) _record.argDestination=va ? (id)b : nil;
    else _record.argSource=va ? (id)b : nil;
    memcpy((uint8_t *)_record.contents+_offset+8*i,&va,8);
}
- (void *)constantDataAtIndex:(NSUInteger)i {
    if (!_record || (i!=2 && i!=3)) return NULL;
    return (uint8_t *)_record.contents+_offset+16+4*(i-2);
}
@end
static id<MTLArgumentEncoder> makeEncoder(void) { return (id)[XeMTLArgumentEncoder new]; }
