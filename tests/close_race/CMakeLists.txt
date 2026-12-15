# SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
# SPDX-License-Identifier: LicenseRef-EnduroSat-1.0

# Host unit test: the idle close of the FP server against the CSP router. A request that arrives
# while the server closes its idle connection must not be lost.
#
# Real code: src/fp_csp_binder.c and the csp-es connection, router, I/O, port, FIFO, buffer, CRC32
# and ID modules. Fakes: the OS layer (fakes/fake_kernel.c: coroutines, virtual time, scripted
# preemption), the FP dispatcher and the csp-es modules that the test does not use.
#
# It needs the dependencies of the functional tests (tests/scripts/setup_environment.sh):
#   cmake -S tests/close_race -B build-close-race
#   cmake --build build-close-race && ctest --test-dir build-close-race --output-on-failure
# 3.21: tests/scripts/run_close_race_test.sh writes a JUnit report with ctest --output-junit.
cmake_minimum_required(VERSION 3.21)

project(fp_csp_binder_close_race LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

set(BINDER_DIR "${PROJECT_SOURCE_DIR}/../..")
set(CSP_ES_PATH "${PROJECT_SOURCE_DIR}/../scripts/deps/csp-es" CACHE PATH "csp-es source tree")
set(FP_PATH "${PROJECT_SOURCE_DIR}/../scripts/deps/fp" CACHE PATH "fp source tree")
set(FP_CFG_DIR "${PROJECT_SOURCE_DIR}/../config/fp" CACHE PATH "fp configuration headers (fp_config.h, fp_arch.h)")

foreach(dep_file "${CSP_ES_PATH}/src/csp_conn.c" "${FP_PATH}/inc/fp_disp.h" "${FP_CFG_DIR}/fp_config.h")
    if(NOT EXISTS "${dep_file}")
        message(FATAL_ERROR "${dep_file} not found: run tests/scripts/setup_environment.sh first")
    endif()
endforeach()

include(FetchContent)

find_package(Catch2 3 QUIET)
if(NOT Catch2_FOUND)
    message(STATUS "Catch2 not found, fetching it...")
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        v3.7.1
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(Catch2)
    list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
endif()

include(CTest)
include(Catch)

add_executable(close_race_test
    test_close_race.cpp
    close_race_scenario.c
    ${BINDER_DIR}/src/fp_csp_binder.c
    ${CSP_ES_PATH}/src/csp_conn.c
    ${CSP_ES_PATH}/src/csp_route.c
    ${CSP_ES_PATH}/src/csp_io.c
    ${CSP_ES_PATH}/src/csp_port.c
    ${CSP_ES_PATH}/src/csp_qfifo.c
    ${CSP_ES_PATH}/src/csp_buffer.c
    ${CSP_ES_PATH}/src/csp_crc32.c
    ${CSP_ES_PATH}/src/csp_id.c
    config/fp_csp_binder_os.c
    fakes/fake_kernel.c
    fakes/fake_csp_env.c
    fakes/fake_fp.c
)

# config/ first: it holds the test copies of csp/autoconfig.h and of the binder configuration
target_include_directories(close_race_test PRIVATE
    ${PROJECT_SOURCE_DIR}/config
    ${PROJECT_SOURCE_DIR}/fakes
    ${PROJECT_SOURCE_DIR}
    ${BINDER_DIR}/inc
    ${CSP_ES_PATH}/include
    ${CSP_ES_PATH}/src
    ${FP_PATH}/inc
    ${FP_CFG_DIR}
)
target_compile_options(close_race_test PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wno-unused-variable -Wno-unused-but-set-variable>)
target_link_libraries(close_race_test PRIVATE Catch2::Catch2WithMain)
catch_discover_tests(close_race_test)

# The orphaned connection host test shares this build: run_close_race_test.sh and its JUnit report cover it too
add_subdirectory(${PROJECT_SOURCE_DIR}/../orphaned_conn ${CMAKE_BINARY_DIR}/orphaned_conn)
