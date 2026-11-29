# AutoGD 0.9.1

AutoGD is a native C++ Geode mod for Geometry Dash Steam 2.2091 and Geode 6.0.0 on Windows x64.

AutoGD uses one autopilot path behind the existing **Autopilot** setting. The optional in-game status line now shows the specific reason when a level cannot be exported.

The level exporter now supports static cube-start layouts containing ordinary solids, hazards, one-way platforms, slopes, common mode portals, speed portals, pads and orbs. It ignores decorations and coins. It still refuses moving/group-controlled or initially disabled objects, unsupported triggers, teleport objects requiring extra destination data, and mechanics whose additional state is not exported. A candidate route is replayed visibly in Geometry Dash at normal speed and is considered successful only if the live run reaches the end.
