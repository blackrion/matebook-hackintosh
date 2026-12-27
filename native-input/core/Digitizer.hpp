// SPDX-License-Identifier: MIT
#pragma once
#include "MtAdapter.hpp"

namespace flmh {
// Same event construction sequence in the bundle and the recording host sink.
template<class API>
bool dispatchCollection(API &api,const Collection &frame,uint64_t timestamp) {
    auto *root=api.create(timestamp,0,2,frame.touch,frame.button,frame.x,frame.y);
    if (!root) return false;
    api.field(root,0xb0016,1);
    api.field(root,0xb0009,frame.touch);
    api.field(root,0xb0007,int(frame.changes));
    for (unsigned i=0; i<frame.count; ++i) {
        const auto &f=frame.children[i];
        auto *child=api.create(timestamp,f.index,2,f.touch,0,f.x,f.y);
        if (!child) {
            api.drop(root);
            return false;
        }
        api.field(child,0xb0009,f.touch);
        api.field(child,0xb0007,int(f.changes));
        api.append(root,child);
        api.drop(child);
    }
    api.dispatch(root);
    api.drop(root);
    return true;
}
}
