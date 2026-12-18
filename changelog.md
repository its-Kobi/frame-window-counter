# Changelog

## v1.1.0

- Reworked click and step tracking: physics steps are now counted from `PlayerObject::update` (one call per 240 Hz step, not per rendered frame), and jump presses/releases are observed through both `GJBaseGameLayer::handleButton` and `PlayerObject::pushButton`/`releaseButton` (de-duplicated per step). Fixes the counter staying at zero.
- The overlay text now refreshes on every `postUpdate` (only rewriting labels whose text actually changed) instead of relying on a revision counter, so the display can no longer freeze.
- Presses are no longer silently dropped while the level is already running (`m_started` check removed); death detection uses the probe's own `destroyPlayer` flag.
- Added a `Show debug info` setting (default on for this build) that shows live probe counters at the bottom-right of the screen: `hb` handleButton calls, `pb` push/release calls, `st` physics steps, `ck` clicks recorded, `ok` measured clicks, `fb` fallback clicks, `rj` rejected presses, `btn` last button id, `p` pending clicks.
- Added diagnostic logging under the `fwc:` prefix and clearer measurement-failure reasons.

## v1.0.0

- Initial release for Geometry Dash 2.2091 (Geode v6.1.0).
- Nan GD-style frame window tally overlay in `PlayLayer`: nine colour-coded buckets (`0-1`, `2`, `3`, `4`, `5-6`, `7-8`, `9-12`, `13-16`, `17-24`) with row labels on the left and counts on the right in `bigFont.fnt`.
- Bottom-left white lines: percentage of clicks in tight windows (`0-1` and `2`) with two decimals, and average frame window with two decimals.
- Per-click measurement in 240 Hz physics steps: snapshots of the real player are kept in a bounded ring buffer and each click is re-tested in a read-only shadow model at offsets of -24..+24 steps (cube, ship and wave; normal gravity, normal size). Unsupported or non-reproducible clicks fall back to the `0-1` bucket.
- Settings: show overlay, overlay position (four corners), scale, opacity, show bottom lines, reset mode (On Death / On New Attempt / Never), reset hotkey (default F9) and a "Reset counters" settings button.
