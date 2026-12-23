// SPDX-License-Identifier: MIT
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include "../xe_tlbinval.h"
#include "../xe_bcs_gen125.h"
#include "../xe_wait_outcome.hpp"

int main() {
	using namespace XeWait;
	using O = WaitOutcome;
	XeBcs::FailureHistory history{};
	auto failed = [&](XeFence f) { return f.slot == 1 && history.failed(f.gen, f.seqno); };
	XeFence canceled{6, 1, 1, 6};
	auto observe = [&] { return classify(false, false, false, false, &canceled, 1, 0, failed); };
	std::mutex lock;
	std::condition_variable ready, wake;
	unsigned waiting = 0;
	std::thread threads[8];
	for (auto &t : threads) t = std::thread([&] {
		std::unique_lock<std::mutex> guard(lock);
		assert(observe() == O::Pending);
		++waiting;
		ready.notify_one();
		assert(wake.wait_for(guard, std::chrono::seconds(3), [&] { return observe() == O::Failed; }));
	});
	{
		std::unique_lock<std::mutex> guard(lock);
		ready.wait(guard, [&] { return waiting == 8; });
		assert(!history.publishStopped(false, 1, 5, [](unsigned) { return false; }));
		assert(observe() == O::Pending);
		assert(history.publishStopped(true, 1, 5, [](unsigned) { return false; }));
	}
	wake.notify_all();
	for (auto &t : threads) t.join();
	assert(observe() == O::Failed);
	for (unsigned i = 1; i <= 10; ++i) {
		XeFence f{i, 1, 1, i};
		assert(failed(f) == (i > 5));
		assert(classify(i <= 5, false, false, false, &f, 1, 0, failed) == (i <= 5 ? O::Completed : O::Failed));
	}
	XeFence reused{6, 1, 2, 6};
	assert(!failed(reused) && failed(canceled));
	assert(classify(true, false, false, false, &reused, 1, 0, failed) == O::Completed);
	XeFence mixed[] = {{3, 2, 1, 3}, canceled, {9, 2, 1, 9}};
	// Replay remains pending, then completes. Only waits covering the ban fail.
	assert(classify(false, false, false, false, mixed, 3, 3, failed) == O::Pending);
	assert(classify(true, false, false, false, mixed, 3, 3, failed) == O::Completed);
	for (unsigned point : {0u, 4u, 6u, 9u}) {
		assert(classify(false, false, false, false, mixed, 3, point, failed) == O::Failed);
		assert(classify(false, true, false, true, mixed, 3, point, failed) == O::Pending);
	}
	mixed[0].point = 6;
	assert(classify(false, false, false, false, mixed, 3, 6, failed) == O::Failed);
	assert(classify(false, false, false, true, &reused, 1, 0, failed) == O::Failed);
	assert(classify(true, false, false, true, &reused, 1, 0, failed) == O::Completed);
	assert(classify(false, false, false, false, mixed, 0, 0, failed) == O::Pending); // WAIT_FOR_SUBMIT
	assert(classify(false, false, true, true, mixed, 0, 0, failed) == O::Pending);
	assert(classify(true, false, true, true, mixed, 3, 6, failed) == O::Completed);
	Set any{}, all{};
	assert(!any.add(O::Failed, false) && !any.add(O::Pending, false));
	assert(any.add(O::Completed, false) && any.completed == 1);
	assert(!all.add(O::Completed, true) && all.add(O::Failed, true) && all.failed);
	puts("wait_outcome PASS");
}
