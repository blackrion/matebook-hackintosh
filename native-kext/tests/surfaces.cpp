// SPDX-License-Identifier: MIT
#include "../XeGraphics/core/SurfaceSessions.hpp"
#include <cassert>
#include <cstdio>
#include <mutex>
#include <thread>

int main() {
    xe::SurfaceSessions<std::mutex> pool;
    constexpr unsigned types[] = {5,6,8};
    constexpr unsigned id = 71;
    uint64_t stale = 0;
    for (unsigned round=0; round<1000; ++round) {
        uint64_t token[3]{};
        std::thread workers[3];
        for (unsigned i=0; i<3; ++i)
            workers[i]=std::thread([&,i]{ token[i]=pool.importSurface(id); });
        for (auto &w : workers) w.join();
        assert(pool.refs(id)==3 && !pool.submit(stale,true));
        auto a=token[round%3], b=token[(round+1)%3], c=token[(round+2)%3];
        // Keep the winner(s) pinned until all three submitters have run.
        uint64_t race[3]{};
        for (unsigned i=0; i<3; ++i)
            workers[i]=std::thread([&,i]{ race[i]=pool.submit(token[i],i==2); });
        for (auto &w : workers) w.join();
        assert(race[2] ? (!race[0] && !race[1]) : (race[0] && race[1]));
        assert(pool.refs(id)==(race[2] ? 4u : 5u));
        for (unsigned i=0; i<3; ++i) if (race[i]) assert(pool.retire(token[i],race[i]));
        auto x=pool.submit(a,false), y=pool.submit(b,false);
        assert(x && y && pool.refs(id)==5 && !pool.submit(c,true));
        assert(!pool.retire(a,x+1) && pool.retire(b,y));
        // Race process death against a completion callback and duplicate closes.
        workers[0]=std::thread([&]{ assert(pool.retire(a,x)); });
        workers[1]=std::thread([&]{ pool.close(a,types[round%3]); });
        workers[2]=std::thread([&]{ pool.close(a,types[(round+1)%3]); });
        for (auto &w : workers) w.join();
        assert(pool.refs(id)==2 && !pool.submit(a,false) && !pool.retire(a,x));
        auto z=pool.submit(c,true);
        assert(z && !pool.submit(b,false) && pool.close(c,8) && !pool.submit(b,true));
        assert(pool.close(b,6) && pool.refs(id)==1);
        auto newClient=pool.importSurface(id);
        assert(newClient && !pool.submit(newClient,false) && pool.retire(c,z));
        auto read=pool.submit(newClient,false);
        assert(read && pool.retire(newClient,read) && pool.close(newClient,5));
        assert(!pool.refs(id));
        stale=newClient;
    }
    puts("Type 5/6/8: 1000 concurrent import, disconnect and retirement rounds passed");
}
