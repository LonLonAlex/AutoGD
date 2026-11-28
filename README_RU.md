# AutoGD

Independent Geometry Dash Geode mod for GD Steam 2.2091 / Geode 6.0.0 /
Windows x64.

The current codebase is maintained directly in this repository. Open
**Settings → AutoGDLevels** in the game's main menu.

## Reinforcement learning (v0.5.0)

The old per-frame binary classifier has been replaced by a compact C++ PPO
actor-critic implementation, adapted to AutoGD's existing 336-feature
observations and current cube/robot controller.

- **Actor:** chooses one of two actions, wait/release or jump/press.
- **Critic:** estimates the expected future return for the current observation.
- **GAE:** gamma 0.99 and lambda 0.95 propagate the result of an obstacle
  attempt through the ordered decisions that preceded it.
- **PPO:** clipped policy objective (0.20), normalized advantages, entropy
  bonus, Adam updates and gradient clipping.
- **Rewards:** a small per-decision cost, +1 for clearing the obstacle and -1
  for dying before clearing it.

PPO only controls optional early decisions inside a bounded timing window.
The existing per-pattern timing calibration remains as a safety fallback, and
known successful timings are replayed unchanged. This is not a full physics
simulator or exact death-frame predictor. Ship, UFO, wave, ball, spider and
swing controllers are still outside the current autopilot's supported modes.

## Persistence and source

PPO parameters and optimizer state are saved to
`autogd-ppo-v1.bin`; per-pattern timings remain in
`autogd-timing-v2.bin`. The previous `autogd-brain-v5.bin` classifier archive
is left untouched because its weights and binary labels are not compatible
with PPO.

The PPO learning method was adapted from the approach described by
[GeoDashML](https://github.com/1SS28/GeoDashML) (MIT-licensed research
project). AutoGD does not import its Geode bridge, menus, server, training
environment, or full solver; the controller, observation pipeline, UI and
timing calibration remain AutoGD's own code.
