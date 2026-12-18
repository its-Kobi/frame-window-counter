#pragma once

#include <Geode/Geode.hpp>

#include <cstdint>

// Frame Window Counter core: a bounded, read-only shadow physics probe.
//
// The probe keeps a ring buffer of the last physics steps of the real player
// state and the click timeline of the current attempt. Every click is later
// re-tested in a small self-contained 240 Hz kinematic model at offsets of
// -24..+24 steps. Nothing in here calls into the game engine to move, damage
// or replay the real player: the simulation only reads snapshots and local
// object rectangles. Clicks that cannot be measured safely (unsupported
// gamemode/gravity/size, portals or interactive objects in the probe range,
// a baseline mismatch, death before evaluation, ...) are counted as a 1-step
// window in the tightest bucket ("0-1").
namespace fwc {

constexpr int kBucketCount = 9;

struct Stats {
	int buckets[kBucketCount] = {};
	int total = 0;
	long long sumWindows = 0;
	std::uint32_t revision = 0; // bumped whenever counters or wording change
};

// ---- PlayLayer lifecycle ---------------------------------------------------

// Called before PlayLayer::init runs: makes `layer` the tracked layer and
// wipes all per-attempt probe state.
void prepareLevel(PlayLayer* layer);

// Called after PlayLayer::init succeeded: new level, fresh counters.
void onLevelReady(PlayLayer* layer);

// Called when PlayLayer::init failed.
void onLevelInitFailed(PlayLayer* layer);

// Called after PlayLayer::resetLevel (new attempt / respawn / restart).
void onResetLevel(PlayLayer* layer);

// Called at the start of PlayLayer::destroyPlayer.
void onDestroyPlayer(PlayLayer* layer, PlayerObject* player);

// ---- GJBaseGameLayer hooks -------------------------------------------------

void onButton(GJBaseGameLayer* layer, bool down, int button, bool isPlayer1);

// beforeStep returns true when the step belongs to the tracked PlayLayer and
// must therefore be followed by afterStep. A falsy return means "not tracked":
// call the original and do nothing else.
bool beforeStep(GJBaseGameLayer* layer);
void afterStep(GJBaseGameLayer* layer);

// ---- Shared state ----------------------------------------------------------

// Manual reset (hotkey / settings button): clears counters and discards clicks
// that are still waiting for measurement.
void resetCounters();

Stats const& stats();
int pendingCount();
bool isActive(GJBaseGameLayer* layer);

} // namespace fwc
