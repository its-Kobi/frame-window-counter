# Frame Window Counter

A Nan GD-style frame-window tally overlay for **Geometry Dash 2.2091** (Geode v6.1.0).

Every jump click is measured in 240 Hz physics steps: the mod keeps a small ring buffer of recent player frames, then replays the click in a lightweight read-only shadow model at offsets `-24 .. +24` steps and counts how many consecutive offsets on each side still survive. The result is tallied into nine colour-coded buckets and shown in the top-left corner of `PlayLayer` (position, scale and opacity are configurable).

## Overlay

```
0-1:    12     <- red
2:       5     <- orange
3:       3     <- yellow
4:       1     <- white
5-6:     7     <- green
7-8:     2     <- light blue
9-12:    1     <- blue/purple
13-16:   0     <- purple
17-24:   0     <- pink
```

* Row labels sit on the left, counts on the right, both in the bold rounded GD font (`bigFont.fnt`) in the bucket colour.
* Bottom-left, two white lines:
  * `Tight clicks: 34.56%` — share of counted clicks that fell into the tightest buckets (`0-1` and `2`).
  * `Average window: 3.21` — arithmetic mean of the measured window size (in 240 Hz physics steps) over all counted clicks.

## How a click is measured

1. **Recording.** While a normal attempt is running, the mod stores a snapshot of the real player after every physics step (`PlayerObject::update`) (position, vertical/horizontal motion, gamemode, ground state, speed, size, gravity modifier) in a 256-step ring buffer. The jump button's press/release timeline is tracked at the same time from `GJBaseGameLayer::handleButton` and `PlayerObject::pushButton`/`releaseButton`, de-duplicated per step. Both keys that control P1 in single-player count; two-player mode is not measured.
2. **Shadow world.** When a click becomes due, the mod collects the physics-relevant objects around the probe corridor from the level (solids, hazards, and "interactive blockers" such as portals, pads, rings or slopes). Purely visual objects and triggers are ignored. The collection is capped at 768 objects; if the area is denser than that, the click is treated as unmeasurable.
3. **Offsets.** For offset `d` the original click is removed from the input timeline and re-inserted `d` steps earlier/later, starting from the real player state just before the shifted click first acts. The shadow then advances in 240 Hz steps to a fixed end step `press + 24 + 112`, i.e. up to ~0.47 s after the shifted click.
4. **Survival.** An offset *survives* if the shadow does not touch a hazard, does not hit the side or underside of a solid, and does not come near an interactive object (portals, pads, rings, slopes, unknown interactive types) before the end step.
5. **Window.** The window is `1 + consecutive surviving offsets before + consecutive surviving offsets after`, capped at 49 (1 + 24 + 24). Clicks are evaluated about 0.57 s after they happen; up to 16 clicks can wait in the queue, and at most one click is simulated per physics step.

### Buckets

| Bucket | Window (steps) | Colour |
|--------|----------------|--------|
| `0-1`  | 1              | red |
| `2`    | 2              | orange |
| `3`    | 3              | yellow |
| `4`    | 4              | white |
| `5-6`  | 5-6            | green |
| `7-8`  | 7-8            | light blue |
| `9-12` | 9-12           | blue/purple |
| `13-16`| 13-16          | purple |
| `17-24`| 17 and above   | pink |

A window can be larger than 24 (up to 49); every window of 17 or more is shown in the last bucket.

### Unmeasurable clicks

A click is counted as a **1-step window in the `0-1` bucket** when it cannot be measured safely:

* it is still pending when the attempt ends (death or reset) and counters are kept (`Never` mode), or it was pushed out of the 16-click queue;
* the player is in an unsupported state anywhere in the probe span: ball, UFO, robot, spider, swing, platformer, upside-down gravity, gravity modifier, mini size, dashing, or on a slope;
* gamemode, speed, size or gravity changes inside the span (portals, speed changes, size portals, ...);
* the shadow cannot reproduce the real click (baseline offset 0 does not survive, e.g. the click used a ring, orb, pad or slope, or the local area is too dense);
* the real player is dead or the attempt is in two-player mode.

This is the same fail-safe convention used by other frame window counters: no measurable slack collapses to the tightest bucket.

## Settings

| Setting | Default | Description |
|---------|---------|-------------|
| Show overlay | on | Master switch for the overlay and the two bottom lines. |
| Overlay position | Top Left | `Top Left`, `Top Right`, `Bottom Left` or `Bottom Right`. Bottom positions leave room for the bottom lines. |
| Overlay scale | 0.7 | 0.3 - 1.6. |
| Overlay opacity | 255 | 40 - 255. |
| Show bottom lines | on | The two white lines at the bottom-left. When off, the tight-click percentage and average window are hidden (averages are still computed internally). |
| Reset counters | On New Attempt | `On Death`: clear when `destroyPlayer` fires. `On New Attempt`: clear each time `resetLevel` runs. `Never`: keep counters across attempts (entering a level or using the reset hotkey/button still clears them). |
| Reset counters hotkey | F9 | Gameplay keybind that clears all counters and discards pending clicks. |
| Reset counters now | button | Settings button that clears all counters immediately. |
| Show debug info | on | Small troubleshooting counters at the bottom-right (`hb`, `pb`, `st`, `ck`, `ok`, `fb`, `rj`, `btn`, `p`). Safe to turn off. |

Entering another level always starts with fresh counters.

## Assumptions and known limitations

* **Shadow model, not the real engine.** The probe never moves, kills or replays the actual `PlayerObject`, never calls checkpoint loading, and never plays sounds or effects; it is a self-contained kinematic approximation. It cannot know about every engine quirk (moving platforms, camera/control objects, physics triggers, breakable blocks or slopes). Those cases fall back to the `0-1` bucket through the baseline check or the object blockers.
* **Physics constants** are per 240 Hz step for normal gravity and normal size:
  * Cube: jump 2.795 px/step (11.18 / 4), gravity 0.0598874 px/step² (0.958199 / 16), terminal fall 3.75 px/step (15 / 4).
  * Ship: acceleration 0.1125 px/step² (~6480 px/s²), caps +1.8 / -1.44 px/step (+432 / -345.6 px/s).
  * Wave: 45° flight at the measured horizontal speed.
  * Horizontal speed is measured from the real snapshots, not from a hard-coded table.
* **Hitboxes** are approximations: cube 30x30 px, ship 30x24 px, wave 18x18 px around the player position; hazard rectangles are shrunk by 22 % on each side; interactive blockers are avoided by a 2 px margin.
* **Bottom two values:** `Tight clicks` is `(bucket 0-1 + bucket 2) / total clicks * 100` with two decimals and a `%` sign; `Average window` is `sum(window) / total clicks` with two decimals, weighted by window size in 240 Hz steps (a 49-step window contributes 49). With no counted clicks both show `0.00`.
* **Timing.** Window measurements arrive about 0.47 s + 0.1 s after the click; clicks made right before a death or restart may therefore be counted as a 1-step fallback (or dropped if the counters reset).
* **Practice mode** is measured like normal play (physics is identical); start-position test mode works the same way. Only the editor is excluded.

## Installation

1. Install [Geode](https://geode-sdk.org/) for Geometry Dash 2.2091.
2. Copy the built `itskobi.framewindowcounter.geode` into your Geode `mods` folder (on Windows: `%LOCALAPPDATA%\Geode\mods`, or the `mods` folder inside your Geode profile).
3. Start the game, enable **Frame Window Counter** in the mod list if needed, and open a level.

## Build

The repository builds automatically with GitHub Actions (`.github/workflows/build.yml`, Windows, Geode v6.1.0 SDK via `geode-sdk/build-geode-mod`). The combined `.geode` is attached to the workflow run as the `Build Output` artifact.
