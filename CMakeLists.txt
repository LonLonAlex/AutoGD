cmake_minimum_required(VERSION 3.29)

project(AutoGD VERSION 0.5.0 LANGUAGES CXX)

include(FetchContent)

# Build the original predictive solver from source. This pins a reviewed upstream
# commit; no prebuilt third-party .geode package is downloaded or installed.
set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    gdsolver_source
    GIT_REPOSITORY https://github.com/gdsolver/gdsolver.git
    GIT_TAG f8af39eab5c68cbe2bcae87cb9ea708b88b1a9c2
    GIT_SHALLOW FALSE
)

FetchContent_GetProperties(gdsolver_source)
if (NOT gdsolver_source_POPULATED)
    FetchContent_Populate(gdsolver_source)
endif()

set(AUTOGD_SOLVER_SOURCE "${gdsolver_source_SOURCE_DIR}")

# Rebrand the source-built mod as AutoGD while keeping its internal namespaces
# and physics/search implementation untouched.
file(READ "${AUTOGD_SOLVER_SOURCE}/mod.json" AUTOGD_UPSTREAM_MOD_JSON)
string(REPLACE "\"id\": \"gdsolver.solver\"" "\"id\": \"autogd.autogd\"" AUTOGD_UPSTREAM_MOD_JSON "${AUTOGD_UPSTREAM_MOD_JSON}")
string(REPLACE "\"name\": \"GD Solver\"" "\"name\": \"AutoGD\"" AUTOGD_UPSTREAM_MOD_JSON "${AUTOGD_UPSTREAM_MOD_JSON}")
string(REPLACE "\"version\": \"v0.8.1\"" "\"version\": \"0.5.0\"" AUTOGD_UPSTREAM_MOD_JSON "${AUTOGD_UPSTREAM_MOD_JSON}")
string(REPLACE "\"description\": \"An automatic TAS solver for Geometry Dash (2.209, Windows / Steam, on Geode 6). It solves a level by playing it — inside the game, from cold.\"" "\"description\": \"AutoGD predictive level solver with reachability search and in-game verification.\"" AUTOGD_UPSTREAM_MOD_JSON "${AUTOGD_UPSTREAM_MOD_JSON}")
string(REPLACE "\"source\": \"https://github.com/gdsolver/gdsolver\"" "\"source\": \"https://github.com/LonLonAlex/AutoGD\"" AUTOGD_UPSTREAM_MOD_JSON "${AUTOGD_UPSTREAM_MOD_JSON}")
string(REPLACE "\"developers\": [\"gdsolver\"]" "\"developers\": [\"AutoGD Project\"]" AUTOGD_UPSTREAM_MOD_JSON "${AUTOGD_UPSTREAM_MOD_JSON}")
file(WRITE "${AUTOGD_SOLVER_SOURCE}/mod.json" "${AUTOGD_UPSTREAM_MOD_JSON}")

# Keep the visible title and on-screen log prefix aligned with the AutoGD name.
file(READ "${AUTOGD_SOLVER_SOURCE}/src/mod/hooks_playmenu.cpp" AUTOGD_PLAYMENU_CPP)
string(REPLACE "this->setTitle(\"GD Solver\");" "this->setTitle(\"AutoGD\");" AUTOGD_PLAYMENU_CPP "${AUTOGD_PLAYMENU_CPP}")
file(WRITE "${AUTOGD_SOLVER_SOURCE}/src/mod/hooks_playmenu.cpp" "${AUTOGD_PLAYMENU_CPP}")

file(READ "${AUTOGD_SOLVER_SOURCE}/src/mod/hooks_menu.cpp" AUTOGD_HOOKS_MENU_CPP)
string(REPLACE "gdsolver:" "AutoGD:" AUTOGD_HOOKS_MENU_CPP "${AUTOGD_HOOKS_MENU_CPP}")
file(WRITE "${AUTOGD_SOLVER_SOURCE}/src/mod/hooks_menu.cpp" "${AUTOGD_HOOKS_MENU_CPP}")

file(READ "${AUTOGD_SOLVER_SOURCE}/src/mod/config.hpp" AUTOGD_CONFIG_HPP)
string(REPLACE "gdsolver.solver.data-root" "autogd.autogd.data-root" AUTOGD_CONFIG_HPP "${AUTOGD_CONFIG_HPP}")
file(WRITE "${AUTOGD_SOLVER_SOURCE}/src/mod/config.hpp" "${AUTOGD_CONFIG_HPP}")

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/about.md" "${AUTOGD_SOLVER_SOURCE}/about.md" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/changelog.md" "${AUTOGD_SOLVER_SOURCE}/changelog.md" COPYONLY)

# The upstream project creates and packages the Geode mod target "gdsolver".
add_subdirectory("${AUTOGD_SOLVER_SOURCE}" "${CMAKE_CURRENT_BINARY_DIR}/gdsolver-source")
add_custom_target(AutoGD DEPENDS gdsolver)
