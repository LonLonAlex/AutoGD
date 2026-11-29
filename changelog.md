# AutoGD 0.8.0

 * Added the native GDsolver reachability-DP core, pinned to upstream commit f8af39eab5c68cbe2bcae87cb9ea708b88b1a9c2.
 * Added static-level CSV export and conservative refusal of portals, triggers, moving/grouped collision geometry and other unsupported objects.
 * Added asynchronous route search and exact press/release injection at the game's processCommands physics-tick boundary.
 * Added visible, normal-speed replay of a candidate plan in Geometry Dash; plans that die in the live game are marked unverified.
 * Kept AutoGD's name, Settings entry, popup layout, Autopilot and HUD toggles.
 * Kept the previous native MultiNEAT/timing controller as an optional fallback.
 * Included the GDsolver MIT license in the Geode package.
 * Limited DP search to one below-normal worker thread and cancel/join it when AutoGD is disabled or the level is exited.
 * Excluded Geometry Dash's non-colliding anti-cheat spike from exported geometry.
