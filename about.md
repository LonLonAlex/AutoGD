# AutoGD — predictive level solver

AutoGD is a Geometry Dash 2.2091 / Geode 6 mod built from the open-source
reachability solver by the gdsolver authors (MIT licensed; see LICENSE-gdsolver).

Instead of learning only from the last death, it searches future player states
on Geometry Dash's 240 Hz physics timeline. It proposes an input plan, replays
that plan through the actual game, and repairs the plan from the real player
state wherever the model and game disagree.

## Using AutoGD

Open a level and press Play. Choose **Solve** in the AutoGD play menu. The
solver searches and verifies a plan in the current game. When it finds a plan
that clears, it replays the verified result.

This is an offline TAS/research tool, not a way to fake a record. While AutoGD
drives, the source solver blocks achievements, statistics, coins and the
level's own record. Replays are marked as bot input. Playing manually with the
mod idle remains normal.

## Scope

The reachability solver supports the Geometry Dash mechanics measured by its
upstream project. Custom levels may contain unsupported gimmicks; the menu
warns about those. Platformer mode is refused because it has steering inputs
outside this solver's one-button-per-tick search model.

## Source and attribution

AutoGD includes adapted source from https://github.com/gdsolver/gdsolver at
commit f8af39eab5c68cbe2bcae87cb9ea708b88b1a9c2. The upstream code's MIT
copyright and permission notice is preserved in LICENSE-gdsolver. The source
is fetched and built as part of CI; no prebuilt upstream mod is used.
