#include "probe.hpp"

#include <Geode/Geode.hpp>
#include <Geode/loader/GameEvent.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

using namespace geode::prelude;

namespace {

bool g_overlayVisible = true;
bool g_rightShiftDown = false;

void showCounterSettings() {
	auto mod = Mod::get();
	if (!mod) return;
	const bool sounds = mod->getSettingValue<bool>("perfect-sounds");
	const std::string message = fmt::format(
		"Overlay: {}\nPerfect-window sounds: {}\n\nChoose an action below. Position, scale, and opacity are available in the mod's Geode settings.",
		g_overlayVisible ? "Visible" : "Hidden", sounds ? "On" : "Off");
	createQuickPopup("Frame Window Counter", message,
		fmt::format("Sounds: {}", sounds ? "On" : "Off"),
		fmt::format("Overlay: {}", g_overlayVisible ? "On" : "Off"),
		[](auto, bool secondButton) {
			auto mod = Mod::get();
			if (!mod) return;
			if (secondButton) {
				g_overlayVisible = !g_overlayVisible;
			} else {
				const bool current = mod->getSettingValue<bool>("perfect-sounds");
				mod->setSettingValue("perfect-sounds", !current);
			}
		});
}

constexpr int kRows = fwc::kBucketCount; // 9

char const* kRowNames[kRows] = {
	"0-1:",
	"2:",
	"3:",
	"4:",
	"5-6:",
	"7-8:",
	"9-12:",
	"13-16:",
	"17-24:",
};

// Row colours, top to bottom: red, orange, yellow, white, green, light blue,
// blue/purple, purple, pink.
cocos2d::ccColor3B const kRowColors[kRows] = {
	{255, 82, 82},
	{255, 150, 40},
	{255, 236, 80},
	{255, 255, 255},
	{90, 235, 110},
	{110, 215, 255},
	{110, 125, 255},
	{185, 105, 255},
	{255, 130, 215},
};

enum class Corner { TopLeft = 0, TopRight = 1, BottomLeft = 2, BottomRight = 3 };

Corner parseCorner(std::string const& value) {
	if (value == "Top Right") return Corner::TopRight;
	if (value == "Bottom Left") return Corner::BottomLeft;
	if (value == "Bottom Right") return Corner::BottomRight;
	return Corner::TopLeft;
}

void setLabelText(cocos2d::CCLabelBMFont* label, std::string& cache, char const* text) {
	if (!label) return;
	if (cache == text) return;
	cache = text;
	label->setString(text);
}

} // namespace

// ---------------------------------------------------------------------------
// PlayLayer: lifecycle hooks + overlay labels
// ---------------------------------------------------------------------------

class $modify(FWCPlayLayer, PlayLayer) {
	struct Fields {
		CCLabelBMFont* rowLabel[kRows] = {};
		CCLabelBMFont* countLabel[kRows] = {};
		CCLabelBMFont* tightLine = nullptr;
		CCLabelBMFont* avgLine = nullptr;
		CCLabelBMFont* debugLine = nullptr;

		// Last text written to each label, so setString only runs on change.
		std::string rowText[kRows];
		std::string tightText;
		std::string avgText;
		std::string debugText;
	};

	bool init(GJGameLevel* level, bool dontCreateObjects) {
		// Make this the tracked layer before the original runs: init calls resetLevel().
		fwc::prepareLevel(this);
		if (!PlayLayer::init(level, dontCreateObjects)) {
			fwc::onLevelInitFailed(this);
			return false;
		}
		fwc::onLevelReady(this);
		buildOverlay();
		return true;
	}

	void resetLevel() {
		PlayLayer::resetLevel();
		fwc::onResetLevel(this);
	}

	void destroyPlayer(PlayerObject* player, GameObject* object) {
		fwc::onDestroyPlayer(this, player);
		PlayLayer::destroyPlayer(player, object);
	}

	void postUpdate(float dt) {
		PlayLayer::postUpdate(dt);
		refreshOverlay();
	}

	void buildOverlay() {
		auto f = m_fields.self();
		for (int i = 0; i < kRows; ++i) {
			auto name = CCLabelBMFont::create(kRowNames[i], "bigFont.fnt");
			if (name) {
				name->setAnchorPoint({0.f, 1.f});
				name->setColor(kRowColors[i]);
				name->setID(fmt::format("fwc-row-{}-label", i));
				this->addChild(name, 1000);
			}
			f->rowLabel[i] = name;

			auto cnt = CCLabelBMFont::create("0", "bigFont.fnt");
			if (cnt) {
				cnt->setAnchorPoint({1.f, 1.f});
				cnt->setColor(kRowColors[i]);
				cnt->setID(fmt::format("fwc-row-{}-count", i));
				this->addChild(cnt, 1000);
			}
			f->countLabel[i] = cnt;
		}

		auto tight = CCLabelBMFont::create("Tight clicks: 0.00%", "bigFont.fnt");
		if (tight) {
			tight->setAnchorPoint({0.f, 0.f});
			tight->setColor({255, 255, 255});
			tight->setID("fwc-tight-line");
			this->addChild(tight, 1000);
		}
		f->tightLine = tight;

		auto avg = CCLabelBMFont::create("Average window: 0.00", "bigFont.fnt");
		if (avg) {
			avg->setAnchorPoint({0.f, 0.f});
			avg->setColor({255, 255, 255});
			avg->setID("fwc-average-line");
			this->addChild(avg, 1000);
		}
		f->avgLine = avg;

		auto dbg = CCLabelBMFont::create("fwc", "bigFont.fnt");
		if (dbg) {
			dbg->setAnchorPoint({1.f, 0.f});
			dbg->setColor({170, 220, 255});
			dbg->setID("fwc-debug-line");
			this->addChild(dbg, 1000);
		}
		f->debugLine = dbg;
	}

	void refreshOverlay() {
		auto f = m_fields.self();
		auto mod = Mod::get();
		if (!mod) return;

		const bool show = mod->getSettingValue<bool>("show-overlay") && g_overlayVisible;
		const bool showLines = mod->getSettingValue<bool>("show-bottom-lines");
		const bool showDebug = mod->getSettingValue<bool>("debug-info");
		const auto scaleSetting = mod->getSettingValue<double>("overlay-scale");
		const auto opacitySetting = mod->getSettingValue<int64_t>("overlay-opacity");
		const std::string position = mod->getSettingValue<std::string>("overlay-position");

		const float scale = std::clamp(static_cast<float>(scaleSetting), 0.2f, 3.0f);
		const int opacity = static_cast<int>(std::clamp<int64_t>(opacitySetting, 0, 255));
		const Corner corner = parseCorner(position);

		const auto win = CCDirector::get()->getWinSize();
		const float margin = 12.f;
		const float rowH = 32.f * scale;
		const float colW = 175.f * scale;
		const float lineScale = std::max(0.35f, scale * 0.85f);
		const float lineStep = 24.f * lineScale;
		const bool bottom = (corner == Corner::BottomLeft || corner == Corner::BottomRight);
		const bool right = (corner == Corner::TopRight || corner == Corner::BottomRight);
		const float colLeft = right ? (win.width - margin - colW) : margin;

		float topY = 0.f;
		if (!bottom) {
			topY = win.height - margin;
		} else {
			// Leave room for the two bottom-left lines when the list sits in a bottom corner.
			topY = margin + (showLines ? (lineStep * 2.f + margin * 0.5f) : 0.f) + static_cast<float>(kRows) * rowH;
		}

		const auto alpha = static_cast<GLubyte>(opacity);

		for (int i = 0; i < kRows; ++i) {
			const float y = topY - static_cast<float>(i) * rowH;
			if (auto name = f->rowLabel[i]) {
				name->setScale(scale);
				name->setOpacity(alpha);
				name->setPosition({colLeft, y});
				name->setVisible(show);
			}
			if (auto cnt = f->countLabel[i]) {
				cnt->setScale(scale);
				cnt->setOpacity(alpha);
				cnt->setPosition({colLeft + colW, y});
				cnt->setVisible(show);
			}
		}

		const float baseY = margin * 0.66f;
		if (auto tight = f->tightLine) {
			tight->setScale(lineScale);
			tight->setOpacity(alpha);
			tight->setPosition({margin, baseY});
			tight->setVisible(show && showLines);
		}
		if (auto avg = f->avgLine) {
			avg->setScale(lineScale);
			avg->setOpacity(alpha);
			avg->setPosition({margin, baseY + lineStep});
			avg->setVisible(show && showLines);
		}

		// ---- counters (refreshed every frame, text only rewritten on change) ----
		const fwc::Stats& stats = fwc::stats();
		char buf[96];
		for (int i = 0; i < kRows; ++i) {
			std::snprintf(buf, sizeof(buf), "%d", stats.buckets[i]);
			setLabelText(f->countLabel[i], f->rowText[i], buf);
		}

		const double total = static_cast<double>(stats.total);
		const double tightPct = stats.total > 0
			? 100.0 * static_cast<double>(stats.buckets[0] + stats.buckets[1]) / total
			: 0.0;
		const double avgWindow = stats.total > 0
			? static_cast<double>(stats.sumWindows) / total
			: 0.0;
		std::snprintf(buf, sizeof(buf), "Tight clicks: %.2f%%", tightPct);
		setLabelText(f->tightLine, f->tightText, buf);
		std::snprintf(buf, sizeof(buf), "Average window: %.2f", avgWindow);
		setLabelText(f->avgLine, f->avgText, buf);

		if (auto dbg = f->debugLine) {
			dbg->setVisible(show && showDebug);
			if (show && showDebug) {
				const fwc::DebugInfo d = fwc::debugInfo();
				dbg->setScale(0.3f);
				dbg->setPosition({win.width - 8.f, 6.f});
				std::snprintf(buf, sizeof(buf), "fwc hb=%d pb=%d st=%d ck=%d ok=%d fb=%d rj=%d btn=%d p=%d",
					d.handleButtons, d.pushButtons, d.steps, d.clicks, d.measured, d.fallback,
					d.rejected, d.lastButton, fwc::pendingCount());
				setLabelText(dbg, f->debugText, buf);
			}
		}
	}
};

// ---------------------------------------------------------------------------
// GJBaseGameLayer: input hook (vanilla / CBF input path)
// ---------------------------------------------------------------------------

class $modify(FWCBaseLayer, GJBaseGameLayer) {
	void handleButton(bool down, int button, bool isPlayer1) {
		fwc::onButton(this, down, button, isPlayer1);
		GJBaseGameLayer::handleButton(down, button, isPlayer1);
	}
};

// ---------------------------------------------------------------------------
// PlayerObject: authoritative input + one update per physics step
// ---------------------------------------------------------------------------

class $modify(FWCPlayerObject, PlayerObject) {
	bool pushButton(PlayerButton button) {
		const bool accepted = PlayerObject::pushButton(button);
		if (accepted) fwc::onPlayerButton(this, static_cast<int>(button), true);
		return accepted;
	}

	bool releaseButton(PlayerButton button) {
		const bool accepted = PlayerObject::releaseButton(button);
		fwc::onPlayerButton(this, static_cast<int>(button), false);
		return accepted;
	}

	void update(float dt) {
		PlayerObject::update(dt);
		fwc::onPlayerUpdate(this);
	}
};

// ---------------------------------------------------------------------------
// Reset hotkey + settings button
// ---------------------------------------------------------------------------

$on_mod(Loaded) {
	KeyboardInputEvent().listen([](cocos2d::enumKeyCodes key, KeyboardInputData& data) {
		if (key != cocos2d::KEY_RightShift) return ListenerResult::Propagate;
		if (data.action == KeyboardInputData::Action::Press && !g_rightShiftDown) {
			g_rightShiftDown = true;
			showCounterSettings();
		} else if (data.action == KeyboardInputData::Action::Release) {
			g_rightShiftDown = false;
		}
		return ListenerResult::Propagate;
	}).leak();

	listenForKeybindSettingPresses("reset-keybind", [](Keybind const&, bool down, bool repeat, double) {
		if (down && !repeat) {
			fwc::resetCounters();
		}
	});

	ButtonSettingPressedEventV3(Mod::get(), "reset-counters-button")
		.listen([](std::string_view buttonKey) {
			if (buttonKey == "reset") {
				fwc::resetCounters();
			}
		})
		.leak();
}
