// ue_wrap/core/walk_timer.h -- [WALK-TIME] profiling for periodic heavy passes.
//
// WHY: a periodic full-GUObjectArray walk (FindObjectByClass / a NumObjects() loop /
// SnapshotActorsByType) runs on the GAME THREAD, so a pass that takes several ms IS a frame-time
// spike. The ~3-4s FPS stutter survived two one-at-a-time walk gates because we GUESSED which walk
// caused it instead of measuring. Wrap each periodic walk in a ScopedWalkTimer and the smoke log
// shows EXACTLY which pass ate the frame, with its duration -- profile the drop, don't assume. Only
// passes over the threshold log (a cheap, gated or skipped walk stays silent), so [WALK-TIME] lines
// ARE the frame-relevant passes, rankable by duration.
//
// The log-assert harness holds the max [WALK-TIME] duration under a frame
// budget -- so an FPS regression (a new or un-gated heavy walk) FAILS the script instead of only
// being felt. Game-thread diagnostic; negligible cost (one steady_clock read per wrapped pass).
//
// walk_stats (Kam 12-12 "low fps for the small amount of PC being used"): the same timers, and the
// perf_probe buckets and the posted-task drain, also add into a per-name total when the dev row
// `perf_top=1` (env VOTVCOOP_PERF_TOP) is on. Every 30 s the top names by ms per pump tick are
// logged as `[perf-top]` lines and the window resets. Off (the default) the cost is one relaxed
// atomic load per timer. Game thread only: an Add from any other thread is dropped.
#pragma once

#include "ue_wrap/core/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <unordered_map>
#include <vector>

namespace ue_wrap {

namespace walk_stats {

struct Row {
    uint64_t ns = 0;
    uint32_t calls = 0;
    uint32_t maxUs = 0;
};

struct State {
    std::atomic<bool> on{false};
    std::thread::id gt{};
    std::unordered_map<const char*, Row> rows;   // keyed by the literal's address (names are literals)
    std::chrono::steady_clock::time_point windowStart{};
    uint64_t ticks = 0;
};

inline State& S() {
    static State s;
    return s;
}

// Arm or disarm from the game thread (the thread recorded is the only one whose Adds count).
inline void SetEnabled(bool on) {
    State& s = S();
    if (on && !s.on.load(std::memory_order_relaxed)) {
        s.gt = std::this_thread::get_id();
        s.rows.clear();
        s.ticks = 0;
        s.windowStart = std::chrono::steady_clock::now();
    }
    s.on.store(on, std::memory_order_relaxed);
}

inline bool Enabled() { return S().on.load(std::memory_order_relaxed); }

inline void Add(const char* name, uint64_t ns) {
    State& s = S();
    if (!s.on.load(std::memory_order_relaxed) || !name) return;
    if (std::this_thread::get_id() != s.gt) return;
    Row& r = s.rows[name];
    r.ns += ns;
    ++r.calls;
    const uint32_t us = static_cast<uint32_t>(ns / 1000u);
    if (us > r.maxUs) r.maxUs = us;
}

// Once per net_pump tick, game thread: counts the tick and, every 30 s, logs the top 15 names.
inline void Tick() {
    State& s = S();
    if (!s.on.load(std::memory_order_relaxed) || std::this_thread::get_id() != s.gt) return;
    ++s.ticks;
    const auto now = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(now - s.windowStart).count();
    if (secs < 30.0) return;
    std::vector<std::pair<const char*, Row>> top(s.rows.begin(), s.rows.end());
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.second.ns > b.second.ns; });
    const double ticks = s.ticks ? static_cast<double>(s.ticks) : 1.0;
    UE_LOGI("[perf-top] last %.0f s: %llu pump ticks (%.1f/s). Mod game-thread cost by name, ms per tick "
            "(names nest: gt:posted_drain > pp:netPumpTick > pp:interactable > sync:*; read sync:* and the "
            "other pp:* as the parts)",
            secs, static_cast<unsigned long long>(s.ticks), s.ticks / secs);
    const size_t n = std::min<size_t>(top.size(), 15);
    for (size_t i = 0; i < n; ++i) {
        const Row& r = top[i].second;
        UE_LOGI("[perf-top] %2zu. %-28s %.3f ms/tick  (%.2f ms/s, %.1f calls/s, max %u us)", i + 1, top[i].first,
                r.ns / 1e6 / ticks, r.ns / 1e6 / secs, r.calls / secs, r.maxUs);
    }
    s.rows.clear();
    s.ticks = 0;
    s.windowStart = now;
}

}  // namespace walk_stats

struct ScopedWalkTimer {
    const char*                           name_;
    std::chrono::steady_clock::time_point t0_;
    explicit ScopedWalkTimer(const char* name)
        : name_(name), t0_(std::chrono::steady_clock::now()) {}
    ~ScopedWalkTimer() {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now() - t0_)
                            .count();
        walk_stats::Add(name_, static_cast<uint64_t>(ns));
        const long long us = ns / 1000;
        // >=1ms -- frame-time-relevant (16.7ms = a fully dropped 60fps frame; even 1-5ms is a felt hitch).
        // A gated/skipped walk costs ~0 and never logs, so the absence of a [WALK-TIME] line is the proof
        // a gate worked. The throttling lives in the caller's gate, not here.
        if (us >= 1000)
            UE_LOGI("[WALK-TIME] %s = %lld us", name_, static_cast<long long>(us));
    }
};

// The same accumulation with no [WALK-TIME] line: for brackets that run every frame (a >=1 ms line
// from them would be spam). Free when walk_stats is off.
struct ScopedTickTimer {
    const char*                           name_;
    bool                                  on_;
    std::chrono::steady_clock::time_point t0_{};
    explicit ScopedTickTimer(const char* name) : name_(name), on_(walk_stats::Enabled()) {
        if (on_) t0_ = std::chrono::steady_clock::now();
    }
    ~ScopedTickTimer() {
        if (on_)
            walk_stats::Add(name_, static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                              std::chrono::steady_clock::now() - t0_).count()));
    }
    ScopedTickTimer(const ScopedTickTimer&) = delete;
    ScopedTickTimer& operator=(const ScopedTickTimer&) = delete;
};

}  // namespace ue_wrap
