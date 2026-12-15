cmake_minimum_required(VERSION 3.29)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoGD VERSION 1.0.1)

# Pin the exact upstream solver revision as a Git submodule. The build action
# checks out submodules recursively before CMake is configured.
set(GDSOLVER_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/vendor/gdsolver")
if (NOT EXISTS "${GDSOLVER_SOURCE_DIR}/src/mod/repair.hpp")
    message(FATAL_ERROR "GDsolver source submodule is missing. Initialize submodules recursively.")
endif()
set(GDSOLVER_MOD_DIR "${GDSOLVER_SOURCE_DIR}/src/mod")

# Compile the original reachability-DP engine as a separate library.
add_library(gdsolver_dp INTERFACE)
target_include_directories(gdsolver_dp INTERFACE "${GDSOLVER_SOURCE_DIR}/dp/src")
target_compile_features(gdsolver_dp INTERFACE cxx_std_17)

add_library(gdsolver_dpcore STATIC
    "${GDSOLVER_SOURCE_DIR}/dp/src/dpcore.cpp"
)
target_link_libraries(gdsolver_dpcore PUBLIC gdsolver_dp)
set_target_properties(gdsolver_dpcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

# GDsolver's optional plain-beside comparison uses an independent DP instance.
add_library(gdsolver_dpcore2 STATIC
    "${GDSOLVER_MOD_DIR}/dp_bridge2.cpp"
)
target_include_directories(gdsolver_dpcore2 PRIVATE "${GDSOLVER_SOURCE_DIR}/src")
target_link_libraries(gdsolver_dpcore2 PRIVATE gdsolver_dp)
set_target_properties(gdsolver_dpcore2 PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (MSVC)
    foreach(target gdsolver_dpcore gdsolver_dpcore2)
        target_compile_options(${target} PRIVATE /O2 /Ob2 /bigobj /permissive- /utf-8)
    endforeach()
else()
    foreach(target gdsolver_dpcore gdsolver_dpcore2)
        if (WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            # Test-only tuning for the user's i7-6700 (Skylake): enable AVX2/BMI2-class
            # instructions while keeping the solver's conservative O2 optimization and
            # disabling FP contraction so route calculations keep their operation order.
            target_compile_options(${target} PRIVATE -O2 -march=skylake -ffp-contract=off)
        else()
            target_compile_options(${target} PRIVATE -O2)
        endif()
    endforeach()
endif()

# Patch the native game-layer driver to suppress GDsolver's own HUD drawing.
# The same hook still performs the physics, checkpoints, and search control.
set(GDSOLVER_AUTOGD_PATCH_DIR "${CMAKE_CURRENT_BINARY_DIR}/gdsolver-search-only")
file(MAKE_DIRECTORY "${GDSOLVER_AUTOGD_PATCH_DIR}/mod")
file(MAKE_DIRECTORY "${GDSOLVER_AUTOGD_PATCH_DIR}/solver")

# Android can expose Geometry Dash's synthetic anti-cheat spike in m_objects
# without the m_anticheatSpike pointer matching it. GD creates this non-colliding
# sentinel last, with object ID 8 at the spawn point (0,105). Do not feed it to
# the DP geometry or count it as a level hazard.
file(READ "${GDSOLVER_SOURCE_DIR}/src/solver/solver.hpp" GDSOLVER_SOLVER_SOURCE)
string(REPLACE
    [=[    PlayLayer* const pl = typeinfo_cast<PlayLayer*>(l);
    GameObject* const anticheat = pl ? pl->m_anticheatSpike : nullptr;
    for (auto* obj : CCArrayExt<GameObject*>(l->m_objects)) {
        if (!obj || obj == anticheat) continue;]=]
    [=[    PlayLayer* const pl = typeinfo_cast<PlayLayer*>(l);
    GameObject* const anticheat = pl ? pl->m_anticheatSpike : nullptr;
#if defined(__ANDROID__)
    GameObject* const lastObject = l->m_objects->count() > 0
        ? static_cast<GameObject*>(l->m_objects->objectAtIndex(l->m_objects->count() - 1))
        : nullptr;
#endif
    for (auto* obj : CCArrayExt<GameObject*>(l->m_objects)) {
#if defined(__ANDROID__)
        const bool antiCheatFallback = obj && obj == lastObject
            && obj->m_objectID == 8
            && std::fabs(obj->getPositionX()) <= 0.01f
            && std::fabs(obj->getPositionY() - 105.0f) <= 0.01f;
        if (!obj || obj == anticheat || antiCheatFallback) continue;
#else
        if (!obj || obj == anticheat) continue;
#endif]=]
    GDSOLVER_SOLVER_EXPORT_PATCHED
    "${GDSOLVER_SOLVER_SOURCE}"
)
if (GDSOLVER_SOLVER_EXPORT_PATCHED STREQUAL GDSOLVER_SOLVER_SOURCE)
    message(FATAL_ERROR "Could not install Android anti-cheat spike geometry filter")
endif()

string(REPLACE
    [=[    if (!l || !l->m_objects) return;
    for (auto* obj : CCArrayExt<GameObject*>(l->m_objects)) {
        if (!obj) continue;
        // Coin extraction (142=secret, 1329=user)]=]
    [=[    if (!l || !l->m_objects) return;
#if defined(__ANDROID__)
    GameObject* const lastObject = l->m_objects->count() > 0
        ? static_cast<GameObject*>(l->m_objects->objectAtIndex(l->m_objects->count() - 1))
        : nullptr;
#endif
    for (auto* obj : CCArrayExt<GameObject*>(l->m_objects)) {
        if (!obj) continue;
#if defined(__ANDROID__)
        const bool antiCheatFallback = obj == lastObject
            && obj->m_objectID == 8
            && std::fabs(obj->getPositionX()) <= 0.01f
            && std::fabs(obj->getPositionY() - 105.0f) <= 0.01f;
        if (antiCheatFallback) continue;
#endif
        // Coin extraction (142=secret, 1329=user)]=]
    GDSOLVER_SOLVER_POIS_PATCHED
    "${GDSOLVER_SOLVER_EXPORT_PATCHED}"
)
if (GDSOLVER_SOLVER_POIS_PATCHED STREQUAL GDSOLVER_SOLVER_EXPORT_PATCHED)
    message(FATAL_ERROR "Could not install Android anti-cheat spike diagnostic filter")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/solver/solver.hpp"
    "${GDSOLVER_SOLVER_POIS_PATCHED}"
)

file(READ "${GDSOLVER_MOD_DIR}/hooks_gamelayer.cpp" GDSOLVER_GAMELAYER_SOURCE)
# The AutoGD HUD is called from the same game-update frame boundary as the
# original GDsolver HUD. This matters: PlayLayer::postUpdate can be delayed by
# native fast batches, while this hook returns to the renderer every frame budget.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/autogd_search_overlay.hpp"
    "${GDSOLVER_AUTOGD_PATCH_DIR}/autogd_search_overlay.hpp"
    COPYONLY
)
string(REPLACE
    "#include \"mod/replaystep.hpp\""
    "#include \"mod/replaystep.hpp\"\n#include \"autogd_search_overlay.hpp\""
    GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY
    "${GDSOLVER_GAMELAYER_SOURCE}"
)
if (GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY STREQUAL GDSOLVER_GAMELAYER_SOURCE)
    message(FATAL_ERROR "Could not add AutoGD search HUD include to hooks_gamelayer.cpp")
endif()
string(REPLACE
    "updateOverlays(this);"
    "autogd_search_overlay::update(this);"
    GDSOLVER_GAMELAYER_PATCHED
    "${GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY}"
)
if (GDSOLVER_GAMELAYER_PATCHED STREQUAL GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY)
    message(FATAL_ERROR "Could not install AutoGD search HUD in hooks_gamelayer.cpp")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_gamelayer.cpp"
    "${GDSOLVER_GAMELAYER_PATCHED}"
)

# Suppress GDsolver's toast notifications. Failures remain in the log while
# AutoGD's own status and Searching screen remain the only presentation.
file(READ "${GDSOLVER_MOD_DIR}/notify.hpp" GDSOLVER_NOTIFY_SOURCE)
string(REPLACE
    "n->show();"
    "/* GDsolver notifications disabled; AutoGD owns presentation. */"
    GDSOLVER_NOTIFY_PATCHED
    "${GDSOLVER_NOTIFY_SOURCE}"
)
if (GDSOLVER_NOTIFY_PATCHED STREQUAL GDSOLVER_NOTIFY_SOURCE)
    message(FATAL_ERROR "Could not suppress GDsolver toast notifications")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/notify.hpp"
    "${GDSOLVER_NOTIFY_PATCHED}"
)

# Increase DP throughput only when the host has spare logical processors.
# Keep the original minimum of 8 total threads on smaller PCs, use at most
# 12 on larger PCs, and leave two logical processors for Geometry Dash/OS.
# Search precision, caps, horizons, and the solver's route logic stay unchanged.
file(READ "${GDSOLVER_MOD_DIR}/repair.hpp" GDSOLVER_REPAIR_SOURCE)
set(GDSOLVER_THREADS_REPLACEMENT [=[
inline const std::string kThreads = [] {
#if defined(__ANDROID__)
    // Keep CPU capacity available for Geometry Dash and Android's render loop.
    // The Windows adaptive thread policy below remains unchanged.
    return std::string("2");
#else
    const unsigned int hardwareThreads = std::thread::hardware_concurrency();
    if (hardwareThreads <= 10) return std::string("8");
    const unsigned int availableThreads = hardwareThreads - 2;
    const unsigned int solverThreads =
        availableThreads < 12 ? availableThreads : 12;
    return std::to_string(solverThreads);
#endif
}();
]=])
string(REPLACE
    "constexpr const char* kThreads = \"8\";"
    "${GDSOLVER_THREADS_REPLACEMENT}"
    GDSOLVER_REPAIR_PATCHED
    "${GDSOLVER_REPAIR_SOURCE}"
)
if (GDSOLVER_REPAIR_PATCHED STREQUAL GDSOLVER_REPAIR_SOURCE)
    message(FATAL_ERROR "Could not install adaptive DP thread count")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/repair.hpp"
    "${GDSOLVER_REPAIR_PATCHED}"
)

# Brand the game window with AutoGD instead of exposing the upstream solver name.
file(READ "${GDSOLVER_MOD_DIR}/trace_io.hpp" GDSOLVER_TRACE_IO_SOURCE)
string(REPLACE
    "std::string t = \"GDSOLVER \" + workerTag() + \" | \";"
    "std::string t = \"Geometry DashAI\";"
    GDSOLVER_TRACE_IO_PATCHED
    "${GDSOLVER_TRACE_IO_SOURCE}"
)
if (GDSOLVER_TRACE_IO_PATCHED STREQUAL GDSOLVER_TRACE_IO_SOURCE)
    message(FATAL_ERROR "Could not replace the GDSolver window title")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/trace_io.hpp"
    "${GDSOLVER_TRACE_IO_PATCHED}"
)

# The hidden verification pass must not earn a record. The final visible replay,
# however, is the actual player-facing clear and must be recorded as a normal run.
# Keep network requests blocked; only local level progress, rewards, stats and saves
# are allowed during that final replay.
file(READ "${GDSOLVER_MOD_DIR}/config.hpp" GDSOLVER_CONFIG_SOURCE)
string(REPLACE
    "inline bool g_started = false;"
    "inline bool g_started = false;\ninline bool finalSolutionShowing();"
    GDSOLVER_CONFIG_WITH_SHOWING_DECL
    "${GDSOLVER_CONFIG_SOURCE}"
)
if (GDSOLVER_CONFIG_WITH_SHOWING_DECL STREQUAL GDSOLVER_CONFIG_SOURCE)
    message(FATAL_ERROR "Could not declare the final-solution recording predicate")
endif()
string(REPLACE
    "inline bool progressBlockActive() { return recordsHeld() && g_cfg.progressBlock; }"
    "inline bool progressBlockActive() { return recordsHeld() && g_cfg.progressBlock && !finalSolutionShowing(); }"
    GDSOLVER_CONFIG_WITH_PROGRESS_GATE
    "${GDSOLVER_CONFIG_WITH_SHOWING_DECL}"
)
if (GDSOLVER_CONFIG_WITH_PROGRESS_GATE STREQUAL GDSOLVER_CONFIG_WITH_SHOWING_DECL)
    message(FATAL_ERROR "Could not allow normal progress on the final replay")
endif()
string(REPLACE
    "inline bool saveBlockActive() { return (sessionRunning() || g_quitDriving) && g_cfg.saveBlock; }"
    "inline bool saveBlockActive() { return (sessionRunning() || g_quitDriving) && g_cfg.saveBlock && !finalSolutionShowing(); }"
    GDSOLVER_CONFIG_WITH_SAVE_GATE
    "${GDSOLVER_CONFIG_WITH_PROGRESS_GATE}"
)
if (GDSOLVER_CONFIG_WITH_SAVE_GATE STREQUAL GDSOLVER_CONFIG_WITH_PROGRESS_GATE)
    message(FATAL_ERROR "Could not allow local saves on the final replay")
endif()
string(REPLACE
    "inline bool g_dpShowSolution = false;"
    "inline bool g_dpShowSolution = false;\ninline bool finalSolutionShowing() { return g_dpShowSolution; }"
    GDSOLVER_CONFIG_PATCHED
    "${GDSOLVER_CONFIG_WITH_SAVE_GATE}"
)
if (GDSOLVER_CONFIG_PATCHED STREQUAL GDSOLVER_CONFIG_WITH_SAVE_GATE)
    message(FATAL_ERROR "Could not define the final-solution recording predicate")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/config.hpp"
    "${GDSOLVER_CONFIG_PATCHED}"
)

file(READ "${GDSOLVER_MOD_DIR}/hooks_system.cpp" GDSOLVER_HOOKS_SYSTEM_SOURCE)
string(REPLACE
    "inline bool statBlockActive() { return recordsHeld(); }"
    "inline bool statBlockActive() { return recordsHeld() && !finalSolutionShowing(); }"
    GDSOLVER_HOOKS_SYSTEM_PATCHED
    "${GDSOLVER_HOOKS_SYSTEM_SOURCE}"
)
if (GDSOLVER_HOOKS_SYSTEM_PATCHED STREQUAL GDSOLVER_HOOKS_SYSTEM_SOURCE)
    message(FATAL_ERROR "Could not allow rewards and statistics on the final replay")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_system.cpp"
    "${GDSOLVER_HOOKS_SYSTEM_PATCHED}"
)

# Native game/search hooks only. Not included:
#   hooks_menu.cpp      - GDsolver menu and autorun UI
#   hooks_playmenu.cpp  - GDsolver Play/Solve/Replay menus
#   hooks_uilayer.cpp   - GDsolver UI-layer controls
#   hooks_keys.cpp      - GDsolver hotkey/UI controller
# The upstream src/main.cpp (its own mod entry point) is also not compiled.
set(GDSOLVER_MOD_SOURCES
    "${GDSOLVER_MOD_DIR}/dp_bridge.cpp"
    "${GDSOLVER_MOD_DIR}/exe_guard.cpp"
    "${GDSOLVER_MOD_DIR}/gd_offsets_check.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_area.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_attempt.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_controller.cpp"
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_gamelayer.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_player.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_playlayer.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_record_gate.cpp"
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_system.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_vtime.cpp"
)

file(GLOB_RECURSE AUTOGD_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(${PROJECT_NAME} SHARED ${AUTOGD_SOURCES} ${GDSOLVER_MOD_SOURCES})
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE "${GDSOLVER_AUTOGD_PATCH_DIR}")
target_include_directories(${PROJECT_NAME} PRIVATE
    "${GDSOLVER_SOURCE_DIR}/src"
    "${GDSOLVER_SOURCE_DIR}/dp/src"
)
target_compile_definitions(${PROJECT_NAME} PRIVATE GDSOLVER_GEODE6=1)
target_link_libraries(${PROJECT_NAME} gdsolver_dpcore gdsolver_dpcore2)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK with the Geode CLI first.")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
 GDSOLVER_GAMELAYER_SOURCE)
# The AutoGD HUD is called from the same game-update frame boundary as the
# original GDsolver HUD. This matters: PlayLayer::postUpdate can be delayed by
# native fast batches, while this hook returns to the renderer every frame budget.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/autogd_search_overlay.hpp"
    "${GDSOLVER_AUTOGD_PATCH_DIR}/autogd_search_overlay.hpp"
    COPYONLY
)
string(REPLACE
    "#include \"mod/replaystep.hpp\""
    "#include \"mod/replaystep.hpp\"\n#include \"autogd_search_overlay.hpp\""
    GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY
    "${GDSOLVER_GAMELAYER_SOURCE}"
)
if (GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY STREQUAL GDSOLVER_GAMELAYER_SOURCE)
    message(FATAL_ERROR "Could not add AutoGD search HUD include to hooks_gamelayer.cpp")
endif()
string(REPLACE
    "updateOverlays(this);"
    "autogd_search_overlay::update(this);"
    GDSOLVER_GAMELAYER_PATCHED
    "${GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY}"
)
if (GDSOLVER_GAMELAYER_PATCHED STREQUAL GDSOLVER_GAMELAYER_WITH_AUTOGD_OVERLAY)
    message(FATAL_ERROR "Could not install AutoGD search HUD in hooks_gamelayer.cpp")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_gamelayer.cpp"
    "${GDSOLVER_GAMELAYER_PATCHED}"
)

# Suppress GDsolver's toast notifications. Failures remain in the log while
# AutoGD's own status and Searching screen remain the only presentation.
file(READ "${GDSOLVER_MOD_DIR}/notify.hpp" GDSOLVER_NOTIFY_SOURCE)
string(REPLACE
    "n->show();"
    "/* GDsolver notifications disabled; AutoGD owns presentation. */"
    GDSOLVER_NOTIFY_PATCHED
    "${GDSOLVER_NOTIFY_SOURCE}"
)
if (GDSOLVER_NOTIFY_PATCHED STREQUAL GDSOLVER_NOTIFY_SOURCE)
    message(FATAL_ERROR "Could not suppress GDsolver toast notifications")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/notify.hpp"
    "${GDSOLVER_NOTIFY_PATCHED}"
)

# Increase DP throughput only when the host has spare logical processors.
# Keep the original minimum of 8 total threads on smaller PCs, use at most
# 12 on larger PCs, and leave two logical processors for Geometry Dash/OS.
# Search precision, caps, horizons, and the solver's route logic stay unchanged.
file(READ "${GDSOLVER_MOD_DIR}/repair.hpp" GDSOLVER_REPAIR_SOURCE)
set(GDSOLVER_THREADS_REPLACEMENT [=[
inline const std::string kThreads = [] {
#if defined(__ANDROID__)
    // Keep CPU capacity available for Geometry Dash and Android's render loop.
    // The Windows adaptive thread policy below remains unchanged.
    return std::string("2");
#else
    const unsigned int hardwareThreads = std::thread::hardware_concurrency();
    if (hardwareThreads <= 10) return std::string("8");
    const unsigned int availableThreads = hardwareThreads - 2;
    const unsigned int solverThreads =
        availableThreads < 12 ? availableThreads : 12;
    return std::to_string(solverThreads);
#endif
}();
]=])
string(REPLACE
    "constexpr const char* kThreads = \"8\";"
    "${GDSOLVER_THREADS_REPLACEMENT}"
    GDSOLVER_REPAIR_PATCHED
    "${GDSOLVER_REPAIR_SOURCE}"
)
if (GDSOLVER_REPAIR_PATCHED STREQUAL GDSOLVER_REPAIR_SOURCE)
    message(FATAL_ERROR "Could not install adaptive DP thread count")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/repair.hpp"
    "${GDSOLVER_REPAIR_PATCHED}"
)

# Brand the game window with AutoGD instead of exposing the upstream solver name.
file(READ "${GDSOLVER_MOD_DIR}/trace_io.hpp" GDSOLVER_TRACE_IO_SOURCE)
string(REPLACE
    "std::string t = \"GDSOLVER \" + workerTag() + \" | \";"
    "std::string t = \"Geometry DashAI\";"
    GDSOLVER_TRACE_IO_PATCHED
    "${GDSOLVER_TRACE_IO_SOURCE}"
)
if (GDSOLVER_TRACE_IO_PATCHED STREQUAL GDSOLVER_TRACE_IO_SOURCE)
    message(FATAL_ERROR "Could not replace the GDSolver window title")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/trace_io.hpp"
    "${GDSOLVER_TRACE_IO_PATCHED}"
)

# The hidden verification pass must not earn a record. The final visible replay,
# however, is the actual player-facing clear and must be recorded as a normal run.
# Keep network requests blocked; only local level progress, rewards, stats and saves
# are allowed during that final replay.
file(READ "${GDSOLVER_MOD_DIR}/config.hpp" GDSOLVER_CONFIG_SOURCE)
string(REPLACE
    "inline bool g_started = false;"
    "inline bool g_started = false;\ninline bool finalSolutionShowing();"
    GDSOLVER_CONFIG_WITH_SHOWING_DECL
    "${GDSOLVER_CONFIG_SOURCE}"
)
if (GDSOLVER_CONFIG_WITH_SHOWING_DECL STREQUAL GDSOLVER_CONFIG_SOURCE)
    message(FATAL_ERROR "Could not declare the final-solution recording predicate")
endif()
string(REPLACE
    "inline bool progressBlockActive() { return recordsHeld() && g_cfg.progressBlock; }"
    "inline bool progressBlockActive() { return recordsHeld() && g_cfg.progressBlock && !finalSolutionShowing(); }"
    GDSOLVER_CONFIG_WITH_PROGRESS_GATE
    "${GDSOLVER_CONFIG_WITH_SHOWING_DECL}"
)
if (GDSOLVER_CONFIG_WITH_PROGRESS_GATE STREQUAL GDSOLVER_CONFIG_WITH_SHOWING_DECL)
    message(FATAL_ERROR "Could not allow normal progress on the final replay")
endif()
string(REPLACE
    "inline bool saveBlockActive() { return (sessionRunning() || g_quitDriving) && g_cfg.saveBlock; }"
    "inline bool saveBlockActive() { return (sessionRunning() || g_quitDriving) && g_cfg.saveBlock && !finalSolutionShowing(); }"
    GDSOLVER_CONFIG_WITH_SAVE_GATE
    "${GDSOLVER_CONFIG_WITH_PROGRESS_GATE}"
)
if (GDSOLVER_CONFIG_WITH_SAVE_GATE STREQUAL GDSOLVER_CONFIG_WITH_PROGRESS_GATE)
    message(FATAL_ERROR "Could not allow local saves on the final replay")
endif()
string(REPLACE
    "inline bool g_dpShowSolution = false;"
    "inline bool g_dpShowSolution = false;\ninline bool finalSolutionShowing() { return g_dpShowSolution; }"
    GDSOLVER_CONFIG_PATCHED
    "${GDSOLVER_CONFIG_WITH_SAVE_GATE}"
)
if (GDSOLVER_CONFIG_PATCHED STREQUAL GDSOLVER_CONFIG_WITH_SAVE_GATE)
    message(FATAL_ERROR "Could not define the final-solution recording predicate")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/mod/config.hpp"
    "${GDSOLVER_CONFIG_PATCHED}"
)

file(READ "${GDSOLVER_MOD_DIR}/hooks_system.cpp" GDSOLVER_HOOKS_SYSTEM_SOURCE)
string(REPLACE
    "inline bool statBlockActive() { return recordsHeld(); }"
    "inline bool statBlockActive() { return recordsHeld() && !finalSolutionShowing(); }"
    GDSOLVER_HOOKS_SYSTEM_PATCHED
    "${GDSOLVER_HOOKS_SYSTEM_SOURCE}"
)
if (GDSOLVER_HOOKS_SYSTEM_PATCHED STREQUAL GDSOLVER_HOOKS_SYSTEM_SOURCE)
    message(FATAL_ERROR "Could not allow rewards and statistics on the final replay")
endif()
file(WRITE
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_system.cpp"
    "${GDSOLVER_HOOKS_SYSTEM_PATCHED}"
)

# Native game/search hooks only. Not included:
#   hooks_menu.cpp      - GDsolver menu and autorun UI
#   hooks_playmenu.cpp  - GDsolver Play/Solve/Replay menus
#   hooks_uilayer.cpp   - GDsolver UI-layer controls
#   hooks_keys.cpp      - GDsolver hotkey/UI controller
# The upstream src/main.cpp (its own mod entry point) is also not compiled.
set(GDSOLVER_MOD_SOURCES
    "${GDSOLVER_MOD_DIR}/dp_bridge.cpp"
    "${GDSOLVER_MOD_DIR}/exe_guard.cpp"
    "${GDSOLVER_MOD_DIR}/gd_offsets_check.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_area.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_attempt.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_controller.cpp"
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_gamelayer.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_player.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_playlayer.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_record_gate.cpp"
    "${GDSOLVER_AUTOGD_PATCH_DIR}/hooks_system.cpp"
    "${GDSOLVER_MOD_DIR}/hooks_vtime.cpp"
)

file(GLOB_RECURSE AUTOGD_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(${PROJECT_NAME} SHARED ${AUTOGD_SOURCES} ${GDSOLVER_MOD_SOURCES})
target_include_directories(${PROJECT_NAME} BEFORE PRIVATE "${GDSOLVER_AUTOGD_PATCH_DIR}")
target_include_directories(${PROJECT_NAME} PRIVATE
    "${GDSOLVER_SOURCE_DIR}/src"
    "${GDSOLVER_SOURCE_DIR}/dp/src"
)
target_compile_definitions(${PROJECT_NAME} PRIVATE GDSOLVER_GEODE6=1)
target_link_libraries(${PROJECT_NAME} gdsolver_dpcore gdsolver_dpcore2)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK with the Geode CLI first.")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
