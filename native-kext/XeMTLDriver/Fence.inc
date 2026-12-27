// SPDX-License-Identifier: MIT
- (id<MTLFence>)newFence {
    XeFence *f=[XeFence new];
    f.device=(id)self;
    return (id)f;
}
