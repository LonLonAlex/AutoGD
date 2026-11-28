# AutoGD 0.4.0

Geode mod for Geometry Dash Steam 2.2091 / Geode 6.0.0 / Windows x64.

## AutoGDLevels

Open the Geometry Dash main menu, select **Settings**, then press **AutoGDLevels**.

The panel has three controls:
- **Autopilot** — automatic actions in supported classic cube and robot sections.
- **Learn from attempts** — saves neural examples and section-specific action outcomes.
- **Show in-game stats** — displays the current neural score and saved experience count.

All visible UI text is English-only to stay compatible with the standard Geometry Dash BMFont glyphs.

## Level-map perception and forward context

AutoGD uses the gameplay-object array that Geometry Dash has already decoded and created from the selected level data. It does not infer collisions from screenshots. It does not currently open or decompress the raw save file on its own.

At the start of a run it fingerprints the loaded gameplay map. For each decision it observes up to 24 relevant upcoming objects within 1800 world units, including object ID/category, world position, relative distance, vertical offset, collider width/height and rotation. Recognized objects include hazards, solids, slopes, pads, rings and portals.

The persistent timing key combines the full map fingerprint, exact target position/type/geometry, player mode/speed/gravity state and the next sequence of up to 16 relevant objects. Similar spikes in different places or on different levels therefore no longer share one generic timing entry.

## Temporal memory and learning

The network has 336 inputs and 48 hidden units. Its input includes the last eight actions (distance, press length, whether a button was pressed and the outcome) as a short working context. This eight-action context is not a limit on the saved experience archive.

All collected training examples remain in a dynamically sized archive saved to `autogd-brain-v5.bin`. The section-specific action archive is saved separately to `autogd-timing-v2.bin`. The new format migrates the old v4 neural weights and stored examples into v5 instead of discarding them.

A failed action is no longer labelled as a successful jump. Failed schedules increment the section's trial index and the next attempt changes timing/press duration. Successful schedules are saved and reused when the same level section is encountered again.

## Button planning and limitations

- **Cube:** one-tick jump taps.
- **Robot:** the saved section plan and neural output can change jump trigger distance and button hold length.
- **Ship, wave, UFO, ball, spider, swing and platformer:** not yet autonomously controlled. They need mode-specific trajectory simulation and continuous press/release planning.

This version has longer-range geometry awareness and persistent temporal context, but it is not yet a full physics-predictive level solver. Hard demons such as Bloodbath are not guaranteed.

## Build

GitHub Actions builds the Windows x64 `.geode` package after each push to `main`. Download the **AutoGD-Windows-x64** artifact from the Actions page after a successful run.
