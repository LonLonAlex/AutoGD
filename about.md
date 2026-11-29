# AutoGD 0.8.0

AutoGD is a native C++ Geode mod for Geometry Dash Steam 2.2091 and Geode 6.0.0 on Windows x64.

The primary autopilot now uses the GDsolver reachability-DP core. It searches a route on a worker thread and feeds the resulting button edges at Geometry Dash's 240 Hz processCommands boundary. The plan is then replayed visibly in the actual game at normal speed and is rejected if the live player dies.

The first DP integration supports only static classic-cube levels. Portals, triggers, moving/grouped collision geometry and other unsupported objects are refused. This is an experimental first integration, not the full GDsolver repair loop.

Open Settings → AutoGDLevels. The AutoGD UI and its existing toggles remain; the “Learn from attempts” switch is now labelled “GDsolver DP route”. Turning that option off retains the previous native MultiNEAT/timing controller as an experimental fallback.
