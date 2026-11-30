cmake_minimum_required(VERSION 3.29)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoGD VERSION 0.9.23)

include(FetchContent)

# Keep the solver core in its own translation unit, isolated from Geode/cocos
# and Windows headers.
FetchContent_Declare(GDSolver
    GIT_REPOSITORY https://github.com/gdsolver/gdsolver.git
    GIT_TAG f8af39eab5c68cbe2bcae87cb9ea708b88b1a9c2
    GIT_SHALLOW FALSE
)
FetchContent_GetProperties(GDSolver)
if (NOT gdsolver_POPULATED)
    FetchContent_Populate(GDSolver)
endif()

add_library(gdsolver_dpcore STATIC
    ${gdsolver_SOURCE_DIR}/dp/src/dpcore.cpp
)
target_include_directories(gdsolver_dpcore PUBLIC
    ${gdsolver_SOURCE_DIR}/dp/src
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
target_link_libraries(${PROJECT_NAME} gdsolver_dpcore)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK with the Geode CLI first.")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
