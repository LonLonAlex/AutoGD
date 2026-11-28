# AutoGD

Independent Geometry Dash Geode mod for GD Steam 2.2091 / Geode 6.0.0 /
Windows x64.

The current codebase is maintained directly in this repository. Open
**Settings → AutoGDLevels** in the game's main menu.

The experimental controller reads level objects, remembers recent actions and
updates section-specific jump timings after attempts. It is not yet a complete
physics-predictive solver and does not guarantee hard-demon clears.

## Learning research

The next learning upgrade is being adapted from the PPO actor-critic training
method in [GeoDashML](https://github.com/1SS28/GeoDashML), which is MIT licensed.
Only the reinforcement-learning method is in scope. Its Geode bridge, menus,
socket server, platform-specific integration, environment and full solver are
not being imported into AutoGD.

The intended adaptation is to train a value estimate of future survival and
an action policy from AutoGD's own observations and attempt outcomes.
