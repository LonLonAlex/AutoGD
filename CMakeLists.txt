cmake_minimum_required(VERSION 3.29)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoGD VERSION 1.0.1)

# The classic-level search engine is maintained as part of AutoGD's source tree.
set(AUTOGD_ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/engine")

add_library(autogd_dp INTERFACE)
target_include_directories(autogd_dp INTERFACE "${AUTOGD_ENGINE_DIR}/dp")
target_compile_features(autogd_dp INTERFACE cxx_std_17)

add_library(autogd_dpcore STATIC
    "${AUTOGD_ENGINE_DIR}/dp/dpcore.cpp"
)
target_link_libraries(autogd_dpcore PUBLIC autogd_dp)
set_target_properties(autogd_dpcore PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(autogd_dpcore2 STATIC
    "${AUTOGD_ENGINE_DIR}/mod/dp_bridge2.cpp"
)
target_include_directories(autogd_dpcore2 PRIVATE
    "${AUTOGD_ENGINE_DIR}"
    "${AUTOGD_ENGINE_DIR}/dp"
)
target_link_libraries(autogd_dpcore2 PRIVATE autogd_dp)
set_target_properties(autogd_dpcore2 PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (MSVC)
    foreach(target autogd_dpcore autogd_dpcore2)
        target_compile_options(${target} PRIVATE /O2 /Ob2 /bigobj /permissive- /utf-8)
    endforeach()
else()
    foreach(target autogd_dpcore autogd_dpcore2)
        if (WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
            target_compile_options(${target} PRIVATE -O2 -march=skylake -ffp-contract=off)
        else()
            target_compile_options(${target} PRIVATE -O2)
        endif()
    endforeach()
endif()

# Compile the original engine hooks directly from AutoGD's own source tree.
set(AUTOGD_ENGINE_SOURCES
    "${AUTOGD_ENGINE_DIR}/mod/dp_bridge.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/exe_guard.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/gd_offsets_check.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_area.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_attempt.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_controller.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_gamelayer.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_player.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_playlayer.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_record_gate.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_system.cpp"
    "${AUTOGD_ENGINE_DIR}/mod/hooks_vtime.cpp"
)

# Only top-level files are AutoGD application sources. Engine implementation
# files are listed explicitly above so test and unused UI translation units
# are never picked up by a recursive glob.
file(GLOB AUTOGD_APP_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
)

add_library(${PROJECT_NAME} SHARED
    ${AUTOGD_APP_SOURCES}
    ${AUTOGD_ENGINE_SOURCES}
)

target_include_directories(${PROJECT_NAME} PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${AUTOGD_ENGINE_DIR}"
    "${AUTOGD_ENGINE_DIR}/dp"
)
target_compile_definitions(${PROJECT_NAME} PRIVATE AUTOGD_GEODE6=1)
target_link_libraries(${PROJECT_NAME}
    autogd_dpcore
    autogd_dpcore2
)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK is not set. Install the Geode SDK with the Geode CLI first.")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)
setup_geode_mod(${PROJECT_NAME})
