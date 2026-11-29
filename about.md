# AutoGD 0.9.0

AutoGD is a native C++ Geode mod for Geometry Dash Steam 2.2091 and Geode 6.0.0 on Windows x64.

The previous experimental controller and its learning archive have been removed. AutoGD now has one autopilot path, one Autopilot setting, and a separate option for the in-game status label.

The current route exporter only supports ordinary cube gameplay on static levels. Portals, triggers, slopes, moving or grouped collision objects, and other unsupported gameplay objects are refused. A candidate route is replayed visibly in Geometry Dash at normal speed and is considered successful only if the live run reaches the end.
