# AutoGD 0.3.1

Geode mod for Geometry Dash Steam 2.2091 / Geode 6.0.0 / Windows x64.

## AutoGDLevels

Open the Geometry Dash main menu, select **Settings**, then press **AutoGDLevels**. The button now lives in its own centered row below the vanilla options buttons.

The panel has three controls:
- **Autopilot** — automatically taps jump in supported classic cube sections.
- **Learn from attempts** — saves neural and timing feedback.
- **Show in-game stats** — displays the current neural score and saved experience count.

All visible UI text is English-only to stay compatible with the standard Geometry Dash BMFont glyphs.

## Level perception

AutoGD reads Geometry Dash gameplay objects directly. It scans up to 16 upcoming objects in a 720-unit lookahead and records player state, object positions, collider dimensions, rotation, IDs and broad gameplay categories.

## Learning and repeated failures

There are two connected learning systems:
- A neural policy (208 input features, 32 hidden units) is updated from successful and failed obstacle observations.
- A per-pattern timing optimizer fingerprints each obstacle and the spacing to the next hazards. When the same pattern kills the player, the next attempt deliberately tries a different jump distance. It searches earlier and later timings instead of repeating the same fixed 68-unit trigger. Successful timings are remembered for that pattern.

The timing archive is saved immediately to `autogd-timing-v1.bin`. The neural weights and all labelled observations are saved to `autogd-brain-v4.bin`. Both files live in Geode's persistent AutoGD data directory. Experience is not stored in a fixed 64-entry ring buffer.

## Known limitations

Automatic actions are still cube jump taps only. The scanner can see other object types and portals, but ship, wave, UFO, ball, robot, spider, swing, dual and portal transitions do not yet have complete action controllers or physics prediction. This is not yet a guaranteed Bloodbath solver.

## Build

GitHub Actions builds the Windows x64 `.geode` package after each push to `main`. Download the **AutoGD-Windows-x64** artifact from the Actions page after a successful run.
