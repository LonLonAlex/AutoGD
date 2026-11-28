# AutoGD

Independent Geometry Dash Geode mod for GD Steam 2.2091 / Geode 6.0.0 /
Windows x64.

Open **Settings → AutoGDLevels** in the game's main menu. AutoGD's own
level-object scanner, cube/robot controller, per-pattern timing fallback and
settings UI remain in this repository.

## Original GeoDashML learning code

The actual learning source files from
[1SS28/GeoDashML](https://github.com/1SS28/GeoDashML) are included unchanged
under their MIT license. Geode places listed resource files in the mod resource
folder; the worker loads the original modules by qualified names from their
adjacent files, keeping the upstream relative import intact:

- `resources/python/gdrl/policy.py`: original PyTorch `ActorCritic`,
  separate actor/critic networks, action sampling and checkpoint support.
- `resources/python/gdrl/ppo.py`: original `RolloutBuffer`, GAE, clipped
  PPO objective, Adam optimizer and gradient clipping.

The native AutoGD mod does not implement a replacement PPO algorithm. It sends
its existing 336-feature observations to a small Python worker; that worker
imports and calls the original `ActorCritic.act`, `RolloutBuffer.add/compute`
and `PPO.update`. A passed hazard gives one reward to the last recorded decision; wait samples
receive no automatic positive reward. A death penalizes the last recorded
decision and marks the current attempt terminal. AutoGD's calibrated timing remains a safety fallback,
and fallback presses are recorded as the action actually executed.

### One-time Python requirement

Install 64-bit Python 3.13 and the two runtime packages:

```bat
py -3.13 -m pip install numpy torch
```

The packaged Python worker starts automatically. The HUD shows `PY LOAD`
during startup and `PY OK` when the original trainer is ready. Python errors
are written to `autogd-ppo-python.log` in the AutoGD Geode persistent data
directory.

The checkpoint `autogd-geodashml-ppo.pt` stores model weights, Adam state,
the partially filled rollout buffer, counters and random-generator state.
It is saved after every death and at least every 16 passed obstacles. The old
`autogd-brain-v5.bin` classifier file is left untouched and is not used by
the new trainer.

Only the original learning files and their MIT license are taken from GeoDashML.
Its Geode bridge, menus, server, training environment, search bot and full
solver are not included.
