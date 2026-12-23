#pragma once
#include "IntelXeFBPacing.h"
namespace intelxepace {
// Validate only after acquiring the display lock. Never wait behind suspend.
template<class Try, class State, class Release>
inline bool beginQuery(Try attempt, State accessible, Release release) {
	if (!attempt()) return false;
	if (accessible()) return true;
	release();
	return false;
}
inline bool queryAccessible(bool stopping, bool suspended, bool mapped, int pipe) {
	return !stopping && !suspended && mapped && (unsigned)pipe < 4;
}
template<class Frame, class Stamp, class Now>
inline PhaseSample queryPhase(Frame frame, Stamp stamp, Now now, uint64_t period, unsigned &number) {
	number = ~0u;
	PhaseSample sample{};
	for (unsigned i = 0; i < 2; ++i) {
		const auto before = frame();
		sample = samplePhase(stamp, now, period);
		if (before == frame()) {
			if (sample.us != ~0u) number = before;
			break;
		}
	}
	return sample;
}
}
