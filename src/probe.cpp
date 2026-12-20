#include "probe.hpp"

#include <Geode/binding/GJBaseGameLayer.hpp>
#include <Geode/binding/GameObject.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/binding/LevelSettingsObject.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/loader/Log.hpp>
#include <Geode/loader/Mod.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

using namespace geode::prelude;

namespace fwc {
namespace {

// ---------------------------------------------------------------------------
// Tunables
// ---------------------------------------------------------------------------

constexpr int kRingSize = 256;                        // power of two, >= 25 + 136 + margin
constexpr int kRingMask = kRingSize - 1;
constexpr int kMaxOffset = 24;                        // offsets tested on each side (240 Hz physics steps)
constexpr int kHorizon = 24;                          // steps simulated after a shifted click (~0.10 s); keeps short hard-level attempts countable
constexpr int kEndAhead = kMaxOffset + kHorizon;      // 136: evaluation starts once this step exists
constexpr int kSpanLen = kMaxOffset + 1 + kEndAhead + 1; // steps [p - 25, p + 136] -> 162 entries
constexpr int kInfRelease = 1 << 28;
constexpr int kMaxPending = 16;
constexpr int kMaxClicks = 512;
constexpr int kMaxWorldObjects = 768;

// All physics below is expressed in per-step units (240 steps per second),
// normal gravity, normal size.
//
// Cube: the classic 60 Hz constants divided by 4 (velocity) and 16
// (acceleration), so four 240 Hz steps reproduce one 60 Hz frame:
//   jump 11.180 px/frame -> 2.795 px/step
//   gravity 0.958199 px/frame^2 -> 0.0598874 px/step^2
//   terminal fall 15 px/frame -> 3.75 px/step
// Ship: ~6480 px/s^2 acceleration, speed caps +432 / -345.6 px/s, converted
// to per-step units.
constexpr double kCubeJumpVelocity = 11.180 / 4.0;
constexpr double kCubeGravity = 0.958199 / 16.0;
constexpr double kCubeMaxFall = 15.0 / 4.0;
constexpr double kShipAccel = 6480.0 / (240.0 * 240.0); // 0.1125 px/step^2
constexpr double kShipMaxRise = 432.0 / 240.0;          // 1.8 px/step
constexpr double kShipMaxFall = 345.6 / 240.0;          // 1.44 px/step
// Wave: 45 degree flight at the player's horizontal speed; no separate constant.

// Approximate player hitboxes (half extents in px).
constexpr double kCubeHalfW = 15.0;
constexpr double kCubeHalfH = 15.0;
constexpr double kShipHalfW = 15.0;
constexpr double kShipHalfH = 12.0;
constexpr double kWaveHalfW = 9.0;
constexpr double kWaveHalfH = 9.0;

constexpr double kLandEps = 0.75;    // tolerance for "was resting on / above a top surface"
constexpr double kCollideEps = 0.05; // tolerance for solid overlap tests
constexpr double kHazardInset = 0.22; // each side of a hazard rect is shrunk by 22 %
constexpr double kBlockerExpand = 2.0; // portals/pads/rings/slopes are avoided by a 2 px margin
constexpr double kGroundY = 0.0;

// ---------------------------------------------------------------------------
// Data
// ---------------------------------------------------------------------------

struct Frame {
	int step = -1;
	double x = 0.0;
	double y = 0.0;
	double vx = 0.0; // x movement of this step: x[step] - x[step - 1]
	double vy = 0.0; // y movement of this step: y[step] - y[step - 1]
	float playerSpeed = 0.f;
	float vehicleSize = 1.f;
	float gravityMod = 1.f;
	std::uint8_t mode = 3; // 0 cube, 1 ship, 2 wave, 3 unsupported
	bool onGround = false;
	bool valid = false;
	bool haveDelta = false;
};

enum class Kind : std::uint8_t { Ignore, Solid, Hazard, Blocker };

struct Rect {
	double l = 0.0;
	double b = 0.0;
	double r = 0.0;
	double t = 0.0;
};

struct Click {
	int pressStep = 0;
	int releaseStep = kInfRelease;
	bool done = false; // evaluated, flushed, discarded or cancelled
};

struct Body {
	double x = 0.0;
	double y = 0.0;
	double vy = 0.0;
	bool onGround = false;
};

struct World {
	std::vector<Rect> solids;
	std::vector<Rect> hazards;  // already inset
	std::vector<Rect> blockers; // portals, pads, rings, slopes, unknown interactives
};

struct State {
	PlayLayer* layer = nullptr;
	Frame ring[kRingSize];
	int stepsDone = 0; // number of completed physics steps in this attempt
	bool attemptDead = false;
	bool src[3] = {false, false, false}; // handleButton P2/P1, PlayerObject hook, and sampled button state
	std::vector<Click> clicks;    // click intervals of this attempt (bounded, see pruneClicks)
	Stats stats;

	// Diagnostics (never reset by counter resets so they stay visible).
	int dbgHandleButtons = 0;
	int dbgPushButtons = 0;
	int dbgSteps = 0;
	int dbgClicks = 0;
	int dbgMeasured = 0;
	int dbgFallback = 0;
	int dbgRejected = 0;
	int dbgLastButton = -1;
	int dbgLogs = 0;
};

State& state() {
	static State s;
	return s;
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

std::string resetModeSetting() {
	auto mod = Mod::get();
	if (!mod) return "On New Attempt";
	return mod->getSettingValue<std::string>("reset-mode");
}

void clearStats() {
	auto& s = state();
	for (int& b : s.stats.buckets) b = 0;
	s.stats.total = 0;
	s.stats.sumWindows = 0;
	++s.stats.revision;
}

void addWindow(int window) {
	auto& s = state();
	window = std::clamp(window, 1, 1 + 2 * kMaxOffset);
	int bucket = 0;
	if (window <= 1) bucket = 0;
	else if (window == 2) bucket = 1;
	else if (window == 3) bucket = 2;
	else if (window == 4) bucket = 3;
	else if (window <= 6) bucket = 4;
	else if (window <= 8) bucket = 5;
	else if (window <= 12) bucket = 6;
	else if (window <= 16) bucket = 7;
	else bucket = 8;
	s.stats.buckets[bucket] += 1;
	s.stats.total += 1;
	s.stats.sumWindows += window;
	++s.stats.revision;

	// A distinct pitch per bucket makes tight clicks audibly distinguishable
	// without shipping external audio assets. Respect the in-mod sound toggle.
	auto mod = Mod::get();
	if (mod && mod->getSettingValue<bool>("perfect-sounds")) {
		static constexpr float pitches[kBucketCount] = {1.55f, 1.4f, 1.27f, 1.16f, 1.06f, 0.98f, 0.9f, 0.82f, 0.74f};
		FMODAudioEngine::sharedEngine()->playEffect("clickButton.ogg", pitches[bucket], 1.f, 0.65f);
	}
}

// Marks every pending click as done without counting it.
void discardPending() {
	for (Click& c : state().clicks) {
		if (!c.done) c.done = true;
	}
}

// Counts every pending click as an unmeasurable 1-step window (bucket "0-1").
void flushPendingAsFallback() {
	auto& s = state();
	for (Click& c : s.clicks) {
		if (c.done) continue;
		c.done = true;
		++s.dbgFallback;
		addWindow(1);
	}
}

bool canRecord(PlayLayer* pl) {
	auto& s = state();
	if (!pl || pl != s.layer || s.attemptDead) return false;
	if (pl->m_isEditor || pl->m_isPaused) return false;
	if (pl->m_levelEndAnimationStarted) return false;
	if (!pl->m_player1 || pl->m_player1->m_isDead) return false;
	if (pl->m_levelSettings && pl->m_levelSettings->m_twoPlayerMode) return false;
	return true;
}

// Stores the real player state after `step`. Read-only with respect to the game.
void captureFrame(PlayLayer* pl, int step) {
	auto& s = state();
	Frame f;
	f.step = step;
	PlayerObject* p = pl ? pl->m_player1 : nullptr;
	if (p) {
		f.x = static_cast<double>(p->m_position.x);
		f.y = static_cast<double>(p->m_position.y);
		f.onGround = p->m_isOnGround;
		f.playerSpeed = p->m_playerSpeed;
		f.vehicleSize = p->m_vehicleSize;
		f.gravityMod = p->m_gravityMod;

		const bool otherMode = p->m_isBall || p->m_isBird || p->m_isRobot || p->m_isSpider ||
			p->m_isSwing || p->m_isPlatformer;
		if (otherMode) f.mode = 3;
		else if (p->m_isDart) f.mode = 2;
		else if (p->m_isShip) f.mode = 1;
		else f.mode = 0;

		const bool normalGravity = !p->m_isUpsideDown &&
			std::fabs(static_cast<double>(p->m_gravityMod) - 1.0) < 0.01;
		const bool normalSize = std::fabs(static_cast<double>(p->m_vehicleSize) - 1.0) < 0.05;
		f.valid = f.mode <= 2 && normalGravity && normalSize && !p->m_isOnSlope &&
			!p->m_isDashing && !p->m_isDead;

		Frame const& prev = s.ring[(step + kRingSize - 1) & kRingMask];
		if (step >= 1 && prev.step == step - 1) {
			f.vx = f.x - prev.x;
			f.vy = f.y - prev.y;
			f.haveDelta = true;
		}
	}
	s.ring[step & kRingMask] = f;
}

// ---------------------------------------------------------------------------
// Clicks
// ---------------------------------------------------------------------------

void enforcePendingCap();

void recordPress(PlayLayer* pl) {
	auto& s = state();
	if (!canRecord(pl)) {
		++s.dbgRejected;
		if (s.dbgLogs < 16) {
			++s.dbgLogs;
			log::info("fwc: press rejected (editor={} paused={} endAnim={} p1={} dead={} twoP={} attemptDead={})",
				pl ? pl->m_isEditor : false, pl ? pl->m_isPaused : false,
				pl ? pl->m_levelEndAnimationStarted : false, pl && pl->m_player1 != nullptr,
				pl && pl->m_player1 ? pl->m_player1->m_isDead : false,
				pl && pl->m_levelSettings ? pl->m_levelSettings->m_twoPlayerMode : false, s.attemptDead);
		}
		return;
	}

	const int step = s.stepsDone + 1;

	// De-duplicate: handleButton and pushButton both report the same physical
	// press during the same step.
	for (auto it = s.clicks.rbegin(); it != s.clicks.rend(); ++it) {
		if (it->releaseStep >= kInfRelease / 2) {
			if (it->pressStep == step) return;
			break;
		}
	}

	Click c;
	c.pressStep = step;
	s.clicks.push_back(c);
	++s.dbgClicks;
	if (s.dbgLogs < 16) {
		++s.dbgLogs;
		log::info("fwc: click #{} recorded at step {} (stepsDone={})", s.dbgClicks, step, s.stepsDone);
	}
	enforcePendingCap();
}

void closeRelease() {
	auto& s = state();
	const int step = s.stepsDone + 1;
	for (auto it = s.clicks.rbegin(); it != s.clicks.rend(); ++it) {
		if (it->releaseStep >= kInfRelease / 2) {
			it->releaseStep = std::max(step, it->pressStep + 1);
			break;
		}
	}
}

// ---------------------------------------------------------------------------
// World snapshot (local objects only)
// ---------------------------------------------------------------------------

Kind classify(GameObjectType type) {
	switch (type) {
		case GameObjectType::Solid:
		case GameObjectType::Breakable:
			return Kind::Solid;
		case GameObjectType::Hazard:
		case GameObjectType::AnimatedHazard:
			return Kind::Hazard;
		case GameObjectType::Decoration:
		case GameObjectType::Collectible:
		case GameObjectType::SecretCoin:
		case GameObjectType::UserCoin:
		case GameObjectType::Modifier:
		case GameObjectType::EnterEffectObject:
			// Purely visual / trigger objects cannot touch the player.
			return Kind::Ignore;
		default:
			// Slopes, portals, pads, rings, collision objects and anything unknown:
			// if the simulated player comes near one of these, the offset counts
			// as "not surviving" and the baseline check makes the click unmeasurable.
			return Kind::Blocker;
	}
}

// Collects the physics-relevant objects around the probe corridor. Returns
// false when the area is too dense to stay inside the bounded budget.
bool buildWorld(PlayLayer* pl, double xMin, double xMax, double yMin, double yMax, World& w) {
	w.solids.clear();
	w.hazards.clear();
	w.blockers.clear();
	if (!pl) return false;
	cocos2d::CCArray* arr = pl->m_objects;
	if (!arr) return true;

	const unsigned int count = arr->count();
	int kept = 0;
	for (unsigned int i = 0; i < count; ++i) {
		CCObject* obj = arr->objectAtIndex(i);
		if (!obj) continue;
		GameObject* go = static_cast<GameObject*>(obj);
		const Kind kind = classify(go->getType());
		if (kind == Kind::Ignore) continue;

		cocos2d::CCRect const& r = go->getObjectRect();
		const double l = static_cast<double>(r.getMinX());
		const double rr = static_cast<double>(r.getMaxX());
		const double bb = static_cast<double>(r.getMinY());
		const double tt = static_cast<double>(r.getMaxY());
		if (!(rr > l) || !(tt > bb)) continue;
		if (rr < xMin || l > xMax || tt < yMin || bb > yMax) continue;

		if (++kept > kMaxWorldObjects) return false;

		const Rect rect{l, bb, rr, tt};
		if (kind == Kind::Solid) {
			w.solids.push_back(rect);
		} else if (kind == Kind::Hazard) {
			const double iw = (rr - l) * kHazardInset;
			const double ih = (tt - bb) * kHazardInset;
			if ((rr - l) - 2.0 * iw > 0.5 && (tt - bb) - 2.0 * ih > 0.5) {
				w.hazards.push_back(Rect{l + iw, bb + ih, rr - iw, tt - ih});
			}
		} else {
			w.blockers.push_back(rect);
		}
	}
	return true;
}

// ---------------------------------------------------------------------------
// Shadow simulation (pure math; never touches the real player)
// ---------------------------------------------------------------------------

void halfExtents(int mode, double& hw, double& hh) {
	if (mode == 1) {
		hw = kShipHalfW;
		hh = kShipHalfH;
	} else if (mode == 2) {
		hw = kWaveHalfW;
		hh = kWaveHalfH;
	} else {
		hw = kCubeHalfW;
		hh = kCubeHalfH;
	}
}

bool overlapsExpanded(double cx, double cy, double hw, double hh, Rect const& r, double expand) {
	return cx + hw > r.l - expand && cx - hw < r.r + expand &&
		cy + hh > r.b - expand && cy - hh < r.t + expand;
}

// Advances the shadow body by one 240 Hz step. Returns false when the shadow
// dies (hazard, solid side/ceiling hit) or hits an unsupported interactive
// object; both mean "this offset does not survive".
bool stepBody(Body& b, bool held, int mode, double vx, double hw, double hh, World const& w) {
	const double prevBot = b.y - hh;
	const double prevTop = b.y + hh;
	b.x += vx;

	if (mode == 0) {
		// Cube
		if (b.onGround) {
			if (held) {
				b.vy = kCubeJumpVelocity;
				b.onGround = false;
			} else {
				b.vy = 0.0;
			}
		}
		if (!b.onGround) {
			b.vy -= kCubeGravity;
			if (b.vy < -kCubeMaxFall) b.vy = -kCubeMaxFall;
		}
	} else if (mode == 1) {
		// Ship
		b.vy += held ? kShipAccel : -kShipAccel;
		b.vy = std::clamp(b.vy, -kShipMaxFall, kShipMaxRise);
		b.onGround = false;
	} else {
		// Wave: 45 degrees, direction follows the button.
		b.vy = held ? vx : -vx;
		b.onGround = false;
	}

	const double newY = b.y + b.vy;

	// --- solids ---
	bool landed = false;
	double landTop = -1.0e18;
	for (Rect const& r : w.solids) {
		if (r.r <= b.x - hw || r.l >= b.x + hw) continue; // no horizontal overlap
		if (b.vy <= 0.0 && prevBot >= r.t - kLandEps) {
			if (newY - hh <= r.t + kCollideEps) {
				if (!landed || r.t > landTop) {
					landed = true;
					landTop = r.t;
				}
				continue;
			}
		}
		if (b.vy > 0.0 && prevTop <= r.b + kLandEps) {
			if (newY + hh >= r.b - kCollideEps) {
				return false; // hit the underside of a block
			}
		}
		if (newY + hh > r.b + kCollideEps && newY - hh < r.t - kCollideEps) {
			return false; // side collision
		}
	}

	// --- ground plane at y = 0 ---
	if (landed && landTop > kGroundY) {
		b.y = landTop + hh;
		b.vy = 0.0;
		b.onGround = true;
	} else if (newY - hh <= kGroundY) {
		b.y = kGroundY + hh;
		b.vy = 0.0;
		b.onGround = true;
	} else if (landed) {
		b.y = landTop + hh;
		b.vy = 0.0;
		b.onGround = true;
	} else {
		if (b.onGround) {
			// Make sure something still supports the player after walking off an edge.
			bool supported = (b.y - hh <= kGroundY + kLandEps);
			if (!supported) {
				for (Rect const& r : w.solids) {
					if (r.r <= b.x - hw || r.l >= b.x + hw) continue;
					if (std::fabs((b.y - hh) - r.t) <= kLandEps) {
						supported = true;
						break;
					}
				}
			}
			if (!supported) b.onGround = false;
		}
		b.y = newY;
	}

	// --- hazards ---
	for (Rect const& h : w.hazards) {
		if (overlapsExpanded(b.x, b.y, hw, hh, h, 0.0)) return false;
	}
	// --- unsupported interactive objects ---
	for (Rect const& u : w.blockers) {
		if (overlapsExpanded(b.x, b.y, hw, hh, u, kBlockerExpand)) return false;
	}
	return true;
}

// All real snapshots in the probe span must exist, be measurable and share the
// same mode / speed / size / gravity.
bool frameConsistent(int spanStart, int spanEnd, int& modeOut) {
	auto& s = state();
	Frame const& base = s.ring[spanStart & kRingMask];
	if (base.step != spanStart || !base.valid) return false;
	for (int j = spanStart; j <= spanEnd; ++j) {
		Frame const& f = s.ring[j & kRingMask];
		if (f.step != j || !f.valid || !f.haveDelta) return false;
		if (!(f.vx > 0.05 && f.vx < 6.0)) return false;
		if (std::fabs(f.vy) > 8.0) return false;
		if (f.mode != base.mode) return false;
		if (std::fabs(f.playerSpeed - base.playerSpeed) > 0.002f) return false;
		if (std::fabs(f.vehicleSize - base.vehicleSize) > 0.02f) return false;
		if (std::fabs(f.gravityMod - base.gravityMod) > 0.01f) return false;
	}
	modeOut = base.mode;
	return true;
}

// Measures one click. Returns the window in steps (1..49), or 0 when the click
// cannot be measured safely and should be counted as a 1-step window.
int measureClick(PlayLayer* pl, Click const& target, char const*& why) {
	auto& s = state();
	const int p = target.pressStep;
	const int spanStart = p - kMaxOffset - 1; // p - 25
	const int spanEnd = p + kEndAhead;        // p + 136
	if (p < 0 || spanStart < 0 || s.stepsDone < spanEnd) {
		why = "span-missing";
		return 0;
	}

	int mode = 0;
	if (!frameConsistent(spanStart, spanEnd, mode)) {
		why = "frames-inconsistent";
		return 0;
	}

	// Held state caused by every *other* click in the probe span.
	std::array<std::uint8_t, kSpanLen> others{};
	for (Click const& c : s.clicks) {
		if (&c == &target) continue;
		const int a = std::max(c.pressStep, spanStart);
		const int b = std::min(c.releaseStep - 1, spanEnd);
		for (int j = a; j <= b; ++j) {
			others[static_cast<std::size_t>(j - spanStart)] = 1;
		}
	}

	// Corridor for the local world snapshot.
	Frame const& fStart = s.ring[spanStart & kRingMask];
	Frame const& fClick = s.ring[(p - 1) & kRingMask];
	double vxMax = 0.0;
	for (int j = spanStart; j <= spanEnd; ++j) {
		Frame const& f = s.ring[j & kRingMask];
		if (f.vx > vxMax) vxMax = f.vx;
	}
	const double xMin = fStart.x - 90.0;
	const double xMax = fStart.x + vxMax * static_cast<double>(spanEnd - spanStart + 4) + 120.0;
	const double yMin = fClick.y - 460.0;
	const double yMax = fClick.y + 460.0;

	World w;
	if (!buildWorld(pl, xMin, xMax, yMin, yMax, w)) {
		why = "world-too-dense";
		return 0;
	}

	double hw = 0.0;
	double hh = 0.0;
	halfExtents(mode, hw, hh);
	const bool infiniteRelease = target.releaseStep >= kInfRelease / 2;

	// Offset d: the target click is removed from the timeline and re-inserted
	// d steps later (or earlier). The shadow always starts from the real state
	// just before the shifted click first takes effect, and runs to the common
	// end step `spanEnd`.
	auto survives = [&](int d) -> bool {
		const int s0 = p + std::min(d, 0) - 1;
		if (s0 < 0) return false;
		Frame const& f0 = s.ring[s0 & kRingMask];
		if (f0.step != s0 || !f0.valid || !f0.haveDelta || f0.mode != mode) return false;
		const double vx = f0.vx;
		if (!(vx > 0.05 && vx < 6.0)) return false;

		Body body;
		body.x = f0.x;
		body.y = f0.y;
		body.onGround = f0.onGround;
		if (f0.onGround) {
			body.vy = 0.0;
		} else if (mode == 0) {
			body.vy = std::clamp(f0.vy, -kCubeMaxFall, kCubeJumpVelocity);
		} else if (mode == 1) {
			body.vy = std::clamp(f0.vy, -kShipMaxFall, kShipMaxRise);
		} else {
			body.vy = f0.vy;
		}

		const int shiftedPress = p + d;
		int shiftedRelease = infiniteRelease ? kInfRelease : target.releaseStep + d;
		if (shiftedRelease <= shiftedPress) shiftedRelease = shiftedPress + 1;

		for (int j = s0 + 1; j <= spanEnd; ++j) {
			bool held = others[static_cast<std::size_t>(j - spanStart)] != 0;
			if (j >= shiftedPress && j < shiftedRelease) held = true;
			if (!stepBody(body, held, mode, vx, hw, hh, w)) return false;
		}
		return true;
	};

	// The real timing must be reproducible by the shadow; otherwise the click
	// is unmeasurable (e.g. it used a ring/pad, a slope, a portal, ...).
	if (!survives(0)) {
		why = "baseline-failed";
		return 0;
	}

	int left = 0;
	int right = 0;
	for (int k = 1; k <= kMaxOffset; ++k) {
		if (!survives(-k)) break;
		++left;
	}
	for (int k = 1; k <= kMaxOffset; ++k) {
		if (!survives(k)) break;
		++right;
	}
	why = "ok";
	return 1 + left + right;
}

void pruneClicks() {
	auto& s = state();
	int minPendingPress = std::numeric_limits<int>::max();
	bool anyPending = false;
	for (Click const& c : s.clicks) {
		if (!c.done) {
			minPendingPress = c.pressStep;
			anyPending = true;
			break;
		}
	}
	const int cutoff = anyPending ? (minPendingPress - kMaxOffset - 8) : (s.stepsDone - 64);
	auto it = std::remove_if(s.clicks.begin(), s.clicks.end(), [cutoff](Click const& c) {
		return c.done && c.pressStep < cutoff && c.releaseStep < cutoff;
	});
	s.clicks.erase(it, s.clicks.end());
	if (s.clicks.size() > static_cast<std::size_t>(kMaxClicks)) {
		s.clicks.erase(s.clicks.begin(), s.clicks.begin() + static_cast<std::ptrdiff_t>(s.clicks.size() - kMaxClicks));
	}
}

void enforcePendingCap() {
	auto& s = state();
	int pending = 0;
	for (Click const& c : s.clicks) {
		if (!c.done) ++pending;
	}
	for (Click& c : s.clicks) {
		if (pending <= kMaxPending) break;
		if (c.done) continue;
		// Too many clicks waiting (turbo / macro spam): settle the oldest as a 1-step fallback.
		c.done = true;
		++s.dbgFallback;
		addWindow(1);
		--pending;
	}
}

void processPending(PlayLayer* pl) {
	auto& s = state();
	for (std::size_t i = 0; i < s.clicks.size(); ++i) {
		Click& c = s.clicks[i];
		if (c.done) continue;
		if (s.stepsDone < c.pressStep + kEndAhead) continue;
		char const* why = "?";
		const int window = measureClick(pl, c, why);
		c.done = true;
		if (window > 0) {
			++s.dbgMeasured;
			addWindow(window);
		} else {
			++s.dbgFallback;
			addWindow(1);
		}
		if (s.dbgLogs < 24) {
			++s.dbgLogs;
			log::info("fwc: click at step {} resolved: window={} ({})", c.pressStep, window > 0 ? window : 1, why);
		}
		// One click (at most 49 bounded shadow runs) per physics step keeps the cost spread out.
		break;
	}
	pruneClicks();
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool isActive(GJBaseGameLayer* layer) {
	auto& s = state();
	return layer != nullptr && s.layer != nullptr && static_cast<GJBaseGameLayer*>(s.layer) == layer;
}

Stats const& stats() {
	return state().stats;
}

DebugInfo debugInfo() {
	auto& s = state();
	DebugInfo d;
	d.handleButtons = s.dbgHandleButtons;
	d.pushButtons = s.dbgPushButtons;
	d.steps = s.dbgSteps;
	d.clicks = s.dbgClicks;
	d.measured = s.dbgMeasured;
	d.fallback = s.dbgFallback;
	d.rejected = s.dbgRejected;
	d.lastButton = s.dbgLastButton;
	return d;
}

int pendingCount() {
	int n = 0;
	for (Click const& c : state().clicks) {
		if (!c.done) ++n;
	}
	return n;
}

void resetCounters() {
	clearStats();
	discardPending();
}

void prepareLevel(PlayLayer* layer) {
	auto& s = state();
	s.layer = layer;
	s.stepsDone = 0;
	s.attemptDead = false;
	s.src[0] = false;
	s.src[1] = false;
	s.src[2] = false;
	s.clicks.clear();
	for (Frame& f : s.ring) f = Frame{};
}

void onLevelReady(PlayLayer* layer) {
	auto& s = state();
	if (layer != s.layer) return;
	clearStats();
	s.stepsDone = 0;
	s.attemptDead = false;
	s.src[0] = false;
	s.src[1] = false;
	s.src[2] = false;
	s.clicks.clear();
	for (Frame& f : s.ring) f = Frame{};
	captureFrame(layer, 0);
	log::info("fwc: level ready");
}

void onLevelInitFailed(PlayLayer* layer) {
	auto& s = state();
	if (layer != s.layer) return;
	s.layer = nullptr;
	s.clicks.clear();
	s.stepsDone = 0;
	s.attemptDead = false;
	for (Frame& f : s.ring) f = Frame{};
}

void onResetLevel(PlayLayer* layer) {
	auto& s = state();
	if (layer != s.layer) return;

	const std::string mode = resetModeSetting();
	if (mode == "On New Attempt") {
		// The counters restart with the attempt, so clicks still waiting for
		// measurement are dropped together with them.
		clearStats();
		discardPending();
	} else if (mode == "Never") {
		// Counters survive the attempt: pending clicks of the finished attempt
		// can no longer be measured, count them as 1-step windows.
		flushPendingAsFallback();
	} else {
		// "On Death": onDestroyPlayer already cleared counters and pending clicks.
		// A reset without a preceding death (manual restart) keeps the counters
		// and only drops the clicks that can no longer be measured.
		discardPending();
	}

	// Fresh timeline for the new attempt (or checkpoint respawn).
	s.stepsDone = 0;
	s.attemptDead = false;
	s.src[0] = false;
	s.src[1] = false;
	s.src[2] = false;
	s.clicks.clear();
	for (Frame& f : s.ring) f = Frame{};
	captureFrame(layer, 0);
}

void onDestroyPlayer(PlayLayer* layer, PlayerObject* player) {
	auto& s = state();
	if (layer != s.layer) return;
	if (player != layer->m_player1) return;
	if (s.attemptDead) return;
	s.attemptDead = true;
	if (resetModeSetting() == "On Death") {
		clearStats();
		discardPending();
	}
}

void onButton(GJBaseGameLayer* layer, bool down, int button, bool isPlayer1) {
	auto& s = state();
	if (!isActive(layer)) return;
	++s.dbgHandleButtons;
	s.dbgLastButton = button;
	if (button != 1) return; // only the jump button

	const int src = isPlayer1 ? 1 : 0;
	const bool before = s.src[0] || s.src[1] || s.src[2];
	s.src[src] = down;
	const bool after = s.src[0] || s.src[1] || s.src[2];
	if (before == after) return;

	if (after) {
		// Press edge: in single-player both keys drive P1, so either source starts a click.
		recordPress(s.layer);
	} else {
		// Release edge: close the newest still-open click.
		closeRelease();
	}
	pruneClicks();
}

void onPlayerButton(PlayerObject* player, int button, bool down) {
	auto& s = state();
	PlayLayer* pl = s.layer;
	if (!pl || player != pl->m_player1) return;
	++s.dbgPushButtons;
	if (button != 1) return;

	// Eclipse's replay bot and some input paths reach PlayerObject directly,
	// while vanilla/CBF also report the same edge through handleButton. Keep
	// both hooks, but feed them into the same held-state edge detector so a
	// replayed press observed by both hooks is counted only once.
	const bool before = s.src[0] || s.src[1] || s.src[2];
	s.src[1] = down;
	const bool after = s.src[0] || s.src[1] || s.src[2];
	if (before == after) return;

	if (after) recordPress(pl);
	else closeRelease();
	pruneClicks();
}

void onPlayerUpdate(PlayerObject* player) {
	auto& s = state();
	PlayLayer* pl = s.layer;
	if (!pl || player != pl->m_player1) return;
	if (pl->m_isEditor || pl->m_isPaused || pl->m_levelEndAnimationStarted) return;
	if (s.attemptDead || player->m_isDead) return;

	// Replay bots can update PlayerObject's held-button state without routing
	// through handleButton or pushButton. Sample the authoritative P1 state once
	// per physics tick as a third input source; the shared edge detector below
	// prevents duplicate counts when ordinary hooks also see the same edge.
	const bool before = s.src[0] || s.src[1] || s.src[2];
	s.src[2] = player->buttonDown(static_cast<PlayerButton>(1));
	const bool after = s.src[0] || s.src[1] || s.src[2];
	if (before != after) {
		if (after) recordPress(pl);
		else closeRelease();
		pruneClicks();
	}

	++s.stepsDone;
	++s.dbgSteps;
	captureFrame(pl, s.stepsDone);
	processPending(pl);

	if (s.stepsDone % 240 == 0 && s.dbgLogs < 40) {
		++s.dbgLogs;
		log::info("fwc: 240 steps (total {}), clicks={} pending={} measured={} fallback={} rejected={} hb={} pb={}",
			s.dbgSteps, s.dbgClicks, pendingCount(), s.dbgMeasured, s.dbgFallback, s.dbgRejected,
			s.dbgHandleButtons, s.dbgPushButtons);
	}
}

} // namespace fwc
