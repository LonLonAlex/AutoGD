cmake_minimum_required(VERSION 3.29)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoGD VERSION 0.7.0)

include(FetchContent)

# Native C++ NEAT core; Python bindings and demos are disabled.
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

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(${PROJECT_NAME} SHARED ${SOURCES})
target_link_libraries(${PROJECT_NAME} PRIVATE MultiNEAT::multineat)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK with the Geode CLI first.")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
