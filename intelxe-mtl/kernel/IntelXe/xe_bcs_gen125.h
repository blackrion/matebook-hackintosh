// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

namespace XeBcs {
enum class Status { Pending, Completed, Failed };
inline Status outcome(bool done, bool canceled) {
	return done ? Status::Completed : canceled ? Status::Failed : Status::Pending;
}
struct Proof {
	uint32_t slot, gen, seqno;
	bool operator==(const Proof &p) const { return slot == p.slot && gen == p.gen && seqno == p.seqno; }
};
struct Readback {
	bool reading;
	bool begin() { if (reading) return false; reading = true; return true; }
	bool finish(uint64_t start, uint64_t current) { reading = false; return start == current; }
};
// Serializes independent scanout BCS page-off against new writer pending marks per SID.
struct ScanReadbackGuard {
	struct Slot { unsigned sid; uint32_t active; bool tainted; };
	Slot slots[8];
	bool busy(unsigned sid) const {
		if (!sid) return false;
		for (const auto &s : slots) if (s.sid == sid && s.active) return true;
		return false;
	}
	bool acquire(unsigned sid) {
		if (!sid) return false;
		unsigned freeIdx = 8;
		for (unsigned i = 0; i < 8; i++) {
			if (slots[i].sid == sid && slots[i].active) {
				slots[i].active++;
				return true;
			}
			if (!slots[i].active && freeIdx == 8) freeIdx = i;
		}
		if (freeIdx == 8) return false;
		slots[freeIdx] = { sid, 1, false };
		return true;
	}
	bool release(unsigned sid) {
		for (auto &s : slots) if (s.sid == sid && s.active) {
			const bool clean = !s.tainted;
			if (--s.active == 0) s = {};
			return clean;
		}
		return false;
	}
	bool admitWrite(unsigned sid) {
		if (!sid) return false;
		for (auto &s : slots) if (s.sid == sid && s.active) { s.tainted = true; return false; }
		return true;
	}
	void taint(unsigned sid) {
		for (auto &s : slots) if (s.active && (!sid || s.sid == sid)) s.tainted = true;
	}
};
inline bool expired(uint64_t now, uint64_t deadline) { return deadline && now >= deadline; }
struct RecoveryBudget {
	unsigned left, last;
	bool busy;
	template<class Request> bool admit(uint32_t gen, Request request) {
		if (__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) return false;
		const bool accepted = __atomic_load_n(&left, __ATOMIC_RELAXED) && last != gen && request();
		if (accepted) { last = gen; __atomic_fetch_sub(&left, 1u, __ATOMIC_RELEASE); }
		__atomic_clear(&busy, __ATOMIC_RELEASE);
		return accepted;
	}
};
enum class Phase { Idle, Reserving, Submitted, Broken };
inline Phase phase(bool reserved, bool published, bool isolated) {
	return isolated ? Phase::Broken : published ? Phase::Submitted : reserved ? Phase::Reserving : Phase::Idle;
}
inline bool canAttach(Phase p, bool matched) {
	return p == Phase::Idle || (matched && (p == Phase::Reserving || p == Phase::Submitted));
}
struct Imports {
	static uint32_t &activeAnchors() { static uint32_t count; return count; }
	struct Ticket {
		void *client, *sync, *owner;
		uint64_t point;
		uint32_t handle;
		bool write;
		uint32_t *anchors;
		bool exact;
		bool unclaim() {
			if (exact || !anchors) return false;
			owner = nullptr;
			return true;
		}
		void detach() {
			if (!anchors) return;
			__atomic_fetch_sub(anchors, 1u, __ATOMIC_RELEASE);
			__atomic_fetch_sub(&activeAnchors(), 1u, __ATOMIC_RELAXED);
			anchors = nullptr;
		}
		bool claim(void *id, void *so, uint64_t wait, void *exec) {
			if (client != id || sync != so || (owner && owner != exec) || !point || wait < point) return false;
			if (wait == point) { exact = true; detach(); }
			owner = exec;
			return true;
		}
	} tickets[16];
	unsigned inFlightImports;
	Ticket *add(void *client, void *sync, uint32_t handle, bool write, uint32_t &anchors) {
		for (auto &t : tickets) if (!t.client) {
			t = {client, sync, nullptr, 0, handle, write, &anchors, false};
			__atomic_fetch_add(&anchors, 1u, __ATOMIC_RELEASE);
			__atomic_fetch_add(&activeAnchors(), 1u, __ATOMIC_RELAXED);
			++inFlightImports;
			return &t;
		}
		return nullptr;
	}
	void drop(Ticket &t) { t.detach(); t = {}; --inFlightImports; }
	void release(void *client, void *sync, uint32_t handle) {
		for (auto &t : tickets) if (t.client && (!client || t.client == client) &&
			(!sync || t.sync == sync) && (!handle || t.handle == handle)) {
			if (t.owner) t.detach(); // replacement precludes rollback, but the EXEC still owns the ticket
			else drop(t);
		}
	}
};
enum class Life { Idle, Testing, Ready, Stopping, Isolated };
inline bool publish(Life state, uint64_t gen, uint64_t current, bool live) {
	return state == Life::Testing && gen == current && live;
}
enum class Submit { Empty, Ring, Notified };
inline Submit submitted(bool wrote, int send) {
	return !wrote ? Submit::Empty : send ? Submit::Ring : Submit::Notified;
}
inline bool allowImport(bool reserving, bool importing, bool published, bool isolated) {
	return !reserving && importing && published && !isolated;
}
template<class Descriptor, class Direction> struct CallerWire {
	Descriptor *md;
	Direction direction;
	CallerWire(Descriptor *d, Direction dir) : md(d), direction(dir) {}
	CallerWire(const CallerWire &) = delete;
	~CallerWire() { md->complete(direction); }
};
inline bool holdWire(bool mapped, bool retired) { return mapped && !retired; }
inline bool home(int result) { return result == 0; }
inline bool recover(bool polling, bool ack, int send, uint64_t elapsed) {
	return polling && !ack && (send || elapsed >= 250000000ull);
}
struct BcsGeneration {
	uint32_t slot, gen, done;
	bool failed(Proof p) const { return slot == p.slot && gen == p.gen && (int32_t)(done - p.seqno) < 0; }
};
// One writer per queue slot. Each packed generation/floor is a single atomic snapshot.
struct FailureHistory {
	uint64_t rows[64];
	bool failed(uint32_t gen, uint32_t seq) const {
		for (auto &row : rows) {
			const uint64_t v = __atomic_load_n(&row, __ATOMIC_ACQUIRE);
			if (!v) break;
			if (uint32_t(v >> 32) == gen) return int32_t(seq - uint32_t(v)) > 0;
		}
		return false;
	}
	template<class Live> bool publishStopped(bool stopped, uint32_t gen, uint32_t done, Live live) {
		if (!stopped) return false;
		uint64_t *free = nullptr;
		for (auto &row : rows) {
			const auto old = uint32_t(__atomic_load_n(&row, __ATOMIC_RELAXED) >> 32);
			if (old == gen) return true;
			if (!old) { free = &row; break; }
		}
		if (!free) for (auto &row : rows) if (!live(uint32_t(row >> 32))) { free = &row; break; }
		if (!free) return false;
		__atomic_store_n(free, (uint64_t(gen) << 32) | done, __ATOMIC_RELEASE);
		return true;
	}
};
inline bool retireSurface(Proof f, BcsGeneration last) {
	return f.slot == last.slot && f.gen == last.gen && !last.failed(f);
}
inline Status attachStatus(Proof p, BcsGeneration last, uint32_t current, bool failed) {
	if (failed || last.failed(p)) return Status::Failed;
	return retireSurface(p, last) || current != p.gen ? Status::Completed : Status::Pending;
}
inline uint32_t stoppedWatermark(uint32_t done, bool dropped, uint32_t first) {
	return dropped && int32_t(done - first) >= 0 ? first - 1 : done;
}
inline bool exportedFailureLive(int objects, int files) { return objects > 0 || files > 0; }
inline bool resourceRetired(bool signaled, bool stoppedFailure, bool oldFailure) {
	return signaled || stoppedFailure || oldFailure;
}
inline bool pageoffReady(unsigned sid, bool pending, bool invalid) { return sid && !pending && !invalid; }
template<class Queue> bool retainQueue(Queue *&head, Queue *q) {
	q->reapNext = head;
	head = q;
	return false;
}
// Only wait may drop the client lock. Re-resolve every input after the last wait.
template<class Wait, class Sample> int snapshotInputs(unsigned n, bool uma, Wait wait, Sample sample) {
	for (unsigned i = 0; i < n; ++i) {
		if (int err = wait(i)) return err;
		if (!uma) if (int err = sample(i)) return err;
	}
	if (uma) for (unsigned i = 0; i < n; ++i) if (int err = sample(i)) return err;
	return 0;
}
inline bool pendingIssue(uint32_t seq) { return seq == 0; }
template<class Issue> uint32_t issueBefore(uint64_t now, uint64_t deadline, Issue issue) {
	return expired(now, deadline) ? 0 : issue();
}
inline bool ggttDone(uint32_t seq, uint64_t deadline, bool acked, bool lockAcquired) {
	if (!lockAcquired) return false;
	return seq ? acked : !deadline;
}
template<class Now, class TryLock, class Sleep>
bool tryLockBefore(uint64_t deadline, Now now, TryLock tryLock, Sleep sleep) {
	for (;;) {
		if (expired(now(), deadline)) return false;
		if (tryLock()) return true;
		if (expired(now(), deadline)) return false;
		sleep();
	}
}
inline bool needsReset(bool stopBusy, bool lockFailed, bool pendingDma, bool unconfirmedQueue) {
	return stopBusy || lockFailed || pendingDma || unconfirmedQueue;
}
struct OrphanInvalid {
	uint32_t ids[64];
	template<class Live> void reset(Live live) {
		for (auto &id : ids) if (id && !live(id)) id = 0;
	}
	void forget(uint32_t id) { if (id) contains(id, true); }
	bool contains(uint32_t id, bool clear = false) {
		for (auto &v : ids) if (v == id) { if (clear) v = 0; return true; }
		return false;
	}
	unsigned available() const {
		unsigned n = 0;
		for (auto v : ids) n += !v;
		return n;
	}
	void cancel(uint32_t id) {
		if (!contains(id)) for (auto &v : ids) if (!v) { v = id; break; }
	}
};
inline bool mtl(uint32_t gfx, bool dgfx) { return !dgfx && gfx == 1270; }
inline bool available(uint32_t gfx, bool dgfx, bool tested) { return dgfx || (mtl(gfx, dgfx) && tested); }
inline int mode(bool dgfx, int requested) {
	return dgfx || (requested >= 0 && requested <= 2) ? requested : 0;
}
inline bool importOnly(bool dgfx, bool guard, uint64_t frame, uint64_t size) {
	return frame ? guard && size >= frame : !dgfx;
}

inline uint64_t pages(uint64_t bytes) { return (bytes + 4095) & ~4095ull; }
inline uint32_t chunkRows(uint64_t bytes) { return bytes >= (64ull << 20) ? 16384 : (uint32_t)(bytes >> 12); }
inline bool completed(bool banned, uint32_t gen, uint32_t expected, uint32_t done, uint32_t seq) {
	return !banned && gen == expected && (int32_t)(done - seq) >= 0;
}
inline bool acknowledged(uint32_t target, uint32_t primary, bool media, uint32_t secondary) {
	return target && primary == target && (!media || secondary == target);
}
inline bool retire(uint32_t start, uint32_t reset, bool hw, bool ack, bool isolated) {
	return start != reset || (!isolated && hw && ack);
}
constexpr uint64_t tile4 = (1ull << 56) | 9; // I915_FORMAT_MOD_4_TILED
struct Layout { uint64_t modifier; uint32_t pitch, cpp, width, height, linPitch; };

// A byte-for-byte legacy linear mirror has no row conversion or auxiliary
// planes. Bound work under the family lock. Typed images keep the BCS path.
inline bool linearReadback(bool enabled, bool toSys, bool reserved, bool sharedWB,
                           const Layout &l, uint64_t len, uint64_t backing, uint64_t pagesSize) {
	return enabled && toSys && reserved && sharedWB && !l.modifier && !l.cpp && !l.pitch &&
		!l.width && !l.height && !l.linPitch && len && !(len & 4095) && len <= (1u << 20) &&
		len == pagesSize && len <= backing;
}

// Private extension carried only on an explicitly tagged UMA CREATE.
constexpr uint32_t geometryFlag = 1u << 30;
constexpr uint32_t geometryChecked = 0x58454731;
inline bool mayPublish(bool failedDependency, bool off, bool mediaTimeout) {
	return off || (mediaTimeout && !failedDependency);
}
template<class Request> struct Create { Request req; Layout layout; };

// Only Linear and Tile4 reach the encoder. Validate before rounding or multiplying.
inline bool valid(const Layout &l, uint64_t backing, uint64_t linear, uint64_t requested) {
	if (l.modifier && l.modifier != tile4) return false;
	if ((l.cpp != 4 && l.cpp != 8) || !l.width || l.width > 16384 || !l.height || l.height > 16384) return false;
	const uint32_t row = l.width * l.cpp;
	if (l.linPitch < row || l.linPitch > (1u << 18) || l.linPitch % l.cpp || l.pitch < row) return false;
	if (l.modifier ? (l.pitch % 128 || l.pitch / 4 > (1u << 18)) : (l.pitch % l.cpp || l.pitch > (1u << 18))) return false;
	const uint64_t rows = l.modifier ? (l.height + 31) & ~31u : l.height;
	return rows * l.pitch <= backing && pages((uint64_t)l.linPitch * l.height) <= linear && (uint64_t)l.linPitch * l.height <= requested && requested <= linear;
}

// Mesa gen125.xml / xe2.xml XY_BLOCK_COPY_BLT. DW1/8 pitch is in dwords
// for Tile4, bytes for linear. Aux, compression and clear addresses stay zero.
// DW6/11 bit 31 is XY_MEM_SYSTEM=1, XY_MEM_LOCAL=0 on both generations.
inline uint32_t encode(uint32_t *dw, uint32_t gfx, uint32_t uc, const Layout &l,
                       bool toSys, bool backingLocal, uint64_t backing, uint64_t linear) {
	const uint32_t mocs = gfx >= 2000 ? uc << 24 : (uc << 1) << 21;
	const uint32_t b = mocs | (l.modifier ? (2u << 30) | (l.pitch / 4 - 1) : l.pitch - 1);
	const uint32_t s = mocs | (l.linPitch - 1);
	const uint64_t dst = toSys ? linear : backing, src = toSys ? backing : linear;
	const uint32_t dims = (1u << 29) | ((l.width - 1) << 14) | (l.height - 1);
	const uint32_t align = gfx == 1270 ? 0xbu : (1u << 3) | (l.cpp == 8 ? 0u : 1u); // VALIGN_4, HALIGN_16/32
	dw[0] = (2u << 29) | (0x41u << 22) | ((l.cpp == 8 ? 3u : 2u) << 19) | 20;
	dw[1] = toSys ? s : b;
	dw[2] = 0;
	dw[3] = (l.height << 16) | l.width;
	dw[4] = (uint32_t)dst; dw[5] = (uint32_t)(dst >> 32);
	dw[6] = (toSys || !backingLocal) ? 1u << 31 : 0;
	dw[7] = 0;
	dw[8] = toSys ? b : s;
	dw[9] = (uint32_t)src; dw[10] = (uint32_t)(src >> 32);
	dw[11] = (!toSys || !backingLocal) ? 1u << 31 : 0;
	dw[12] = dw[13] = dw[14] = dw[15] = 0;
	dw[16] = dw[19] = dims;
	dw[17] = dw[20] = 0; // LOD 0, QPitch 0, depth 1
	dw[18] = dw[21] = align;
	return 22;
}
}
