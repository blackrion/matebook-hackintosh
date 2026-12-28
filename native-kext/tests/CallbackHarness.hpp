// SPDX-License-Identifier: MIT
#pragma once
#include <cassert>
#include <condition_variable>
#include <mutex>
#include <thread>
struct CallbackLock {
    std::mutex gate;
    std::condition_variable_any changed;
    void lock() { gate.lock(); }
    void unlock() { gate.unlock(); }
    void *thread() { static thread_local int id; return &id; }
    void sleep(void *) { changed.wait(*this); }
    void wake(void *) { changed.notify_all(); }
};
struct CallbackTarget {
    unsigned calls=0, refs=1;
    void retain() { ++refs; }
    void release() { assert(refs>1); --refs; }
};
