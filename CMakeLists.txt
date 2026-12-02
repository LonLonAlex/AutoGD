cmake_minimum_required(VERSION 3.29)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoGD VERSION 1.0.0)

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
    const unsigned int hardwareThreads = std::thread::hardware_concurrency();
    if (hardwareThreads <= 10) return std::string("8");
    const unsigned int availableThreads = hardwareThreads - 2;
    const unsigned int solverThreads =
        availableThreads < 12 ? availableThreads : 12;
    return std::to_string(solverThreads);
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
    "${GDSOLVER_MOD_DIR}/hooks_system.cpp"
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
