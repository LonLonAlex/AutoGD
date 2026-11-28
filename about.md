# AutoGD 0.4.0

AutoGD is an independent Geode mod for Geometry Dash Steam 2.2091 and Geode
6.0.0 on Windows x64.

The current controller reads Geometry Dash's decoded level objects, uses
look-ahead geometry, remembers recent actions and adjusts jump timing after
failed attempts. Its source is maintained in this repository under src/.

## Controls

Open the Geometry Dash main menu, choose Settings, then press AutoGDLevels.
The panel contains Autopilot, Learn from attempts and Show in-game stats.

## Current limits

The controller is still experimental. It does not yet have a validated
trajectory predictor for all game modes, and it is not guaranteed to clear
hard demons such as Bloodbath.
