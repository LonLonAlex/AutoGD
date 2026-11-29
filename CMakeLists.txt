cmake_minimum_required(VERSION 3.29)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoGD VERSION 0.7.0)

include(FetchContent)

# Keep the existing native NEAT trainer available as a fallback when the DP
# route option is disabled.
set(MULTINEAT_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
set(MULTINEAT_BUILD_DEMO OFF CACHE BOOL "" FORCE)
set(MULTINEAT_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(MultiNEAT2
    GIT_REPOSITORY https://github.com/peter-ch/MultiNEAT2.git
    GIT_TAG 9582e8864d175e0f46cb52876c228168608b3fc3
    GIT_SHALLOW FALSE
)
FetchContent_MakeAvailable(MultiNEAT2)

# Native GDsolver reachability-DP core. Pin the exact upstream revision so the
# planner used by AutoGD is reproducible and never downloads a moving branch.
FetchContent_Declare(GDSolver
    GIT_REPOSITORY https://github.com/gdsolver/gdsolver.git
    GIT_TAG f8af39eab5c68cbe2bcae87cb9ea708b88b1a9c2
    GIT_SHALLOW FALSE
)
FetchContent_GetProperties(GDSolver)
if (NOT gdsolver_POPULATED)
    FetchContent_Populate(GDSolver)
endif()

# Compile the solver's one translation unit separately from Geode/cocos headers.
# This keeps the Windows macro namespace away from the solver and keeps search
# work off the game's render/update thread.
add_library(gdsolver_dpcore STATIC
    ${gdsolver_SOURCE_DIR}/dp/src/dpcore.cpp
)
target_include_directories(gdsolver_dpcore PUBLIC
    ${gdsSolver_SOURCE_DIR}/dp/src
)
target_compile_features(gdsolver_dpcore PUBLIC cxx_std_17)
set_target_properties(gdsolver_dpcore PROPERTIES POSITION_INDEPENDENT_CODE ON)
if (MSVC)
    target_compile_options(gdsolver_dpcore PRIVATE /O2 /Ob2 /bigobj /permissive- /utf-8)
else()
    target_compile_options(gdsolver_dpcore PRIVATE -O2)
endif()

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(${PROJECT_NAME} SHARED ${SOURCES})
target_link_libraries(${PROJECT_NAME} MultiNEAT::multineat gdsolver_dpcore)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK with the Geode CLI first.")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
