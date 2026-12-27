// SPDX-License-Identifier: MIT
// Prototype events are process-local. Signal only after the GPU fence.
@interface XeSharedEvent : NSObject
@property uint64_t signaledValue;
@end
@implementation XeSharedEvent {
    NSCondition *_condition;
    uint64_t _value;
}
- (instancetype)init {
    if ((self = [super init])) _condition = [NSCondition new];
    return self;
}
- (uint64_t)signaledValue {
    [_condition lock];
    uint64_t value = _value;
    [_condition unlock];
    return value;
}
- (void)setSignaledValue:(uint64_t)value {
    [_condition lock];
    if (value > _value) {
        _value = value;
        [_condition broadcast];
    }
    [_condition unlock];
}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)ms {
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
    [_condition lock];
    while (_value < value && [_condition waitUntilDate:deadline]) {
    }
    BOOL ready = _value >= value;
    [_condition unlock];
    return ready;
}
@end
@interface XeMTLDepthStencilState : NSObject
@property BOOL stencil, replace;
@end
@implementation XeMTLDepthStencilState
@end
