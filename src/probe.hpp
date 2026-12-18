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
//
// Inputs are observed twice (GJBaseGameLayer::handleButton and
// PlayerObject::pushButton/releaseButton) and de-duplicated per step, so the
// probe keeps working whether the game routes input through handleButton
// (vanilla / Click Between Frames) or directly into the player object.
// Physics steps are counted from PlayerObject::update (P1), which the game
// calls once per 240 Hz step.
namespace fwc {

constexpr int kBucketCount = 9;

struct Stats {
	int buckets[kBucketCount] = {};
	int total = 0;
	long long sumWindows = 0;
	std::uint32_t revision = 0; // bumped whenever counters change
};

// Live diagnostics (shown on screen when the debug-info setting is on).
struct DebugInfo {
	int handleButtons = 0; // GJBaseGameLayer::handleButton calls seen for this layer
	int pushButtons = 0;   // PlayerObject push/release calls seen for P1
	int steps = 0;         // physics steps observed in total
	int clicks = 0;        // clicks recorded in total
	int measured = 0;      // clicks resolved by the shadow model
	int fallback = 0;      // clicks counted as a fallback 1-step window
	int rejected = 0;      // presses ignored because the level was not recordable
	int lastButton = -1;   // last button id passed to handleButton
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

// ---- Game hooks ------------------------------------------------------------

// GJBaseGameLayer::handleButton
void onButton(GJBaseGameLayer* layer, bool down, int button, bool isPlayer1);

// PlayerObject::pushButton / releaseButton
void onPlayerButton(PlayerObject* player, int button, bool down);

// PlayerObject::update (one call per physics step)
void onPlayerUpdate(PlayerObject* player);

// ---- Shared state ----------------------------------------------------------

// Manual reset (hotkey / settings button): clears counters and discards clicks
// that are still waiting for measurement.
void resetCounters();

Stats const& stats();
DebugInfo debugInfo();
int pendingCount();
bool isActive(GJBaseGameLayer* layer);

} // namespace fwc
