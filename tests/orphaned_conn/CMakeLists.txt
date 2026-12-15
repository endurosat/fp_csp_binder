# SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
# SPDX-License-Identifier: LicenseRef-EnduroSat-1.0

# Host unit test: a client request that fp refuses after the binder opened its CSP connection, and whose session
# close fp could not run before the request returned. The binder must close that connection itself.
#
# Real code: src/fp_csp_binder.c and src/fp_csp_binder_callbacks.c. Fakes: the CSP API (fakes/fake_csp.c counts
# the connections) and the fp session manager (fakes/fake_fp.c), whose request functions open the session
# through the binder's p_open and then close it at once, defer the close or drop it.
#
# tests/scripts/run_close_race_test.sh builds and runs it with the close race test (tests/close_race adds this
# directory), so its results are in that JUnit report. It needs the dependencies of the functional tests
# (tests/scripts/setup_environment.sh). On its own:
#   cmake -S tests/orphaned_conn -B build-orphaned-conn
#   cmake --build build-orphaned-conn && ctest --test-dir build-orphaned-conn --output-on-failure
cmake_minimum_required(VERSION 3.21)

project(fp_csp_binder_orphaned_conn LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

set(BINDER_DIR "${PROJECT_SOURCE_DIR}/../..")
set(CSP_ES_PATH "${PROJECT_SOURCE_DIR}/../scripts/deps/csp-es" CACHE PATH "csp-es source tree")
set(FP_PATH "${PROJECT_SOURCE_DIR}/../scripts/deps/fp" CACHE PATH "fp source tree")
set(FP_CFG_DIR "${PROJECT_SOURCE_DIR}/../config/fp" CACHE PATH "fp configuration headers (fp_config.h, fp_arch.h)")

foreach(dep_file "${CSP_ES_PATH}/include/csp/csp.h" "${FP_PATH}/inc/fp_disp.h" "${FP_CFG_DIR}/fp_config.h")
    if(NOT EXISTS "${dep_file}")
        message(FATAL_ERROR "${dep_file} not found: run tests/scripts/setup_environment.sh first")
    endif()
endforeach()

include(FetchContent)

# Built on its own, or as part of the close race test build (tests/close_race), which already has Catch2
if(NOT TARGET Catch2::Catch2WithMain)
    find_package(Catch2 3 QUIET)
endif()
if(NOT TARGET Catch2::Catch2WithMain)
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

add_executable(orphaned_conn_test
    test_orphaned_conn.cpp
    orphaned_conn_scenario.c
    ${BINDER_DIR}/src/fp_csp_binder.c
    ${BINDER_DIR}/src/fp_csp_binder_callbacks.c
    config/fp_csp_binder_os.c
    fakes/fake_csp.c
    fakes/fake_fp.c
)

# config/ first: its fp_csp_binder_cfg.h replaces the one of the close race test, whose other configuration
# headers (OS port, CSP access, csp/autoconfig.h) this test shares
target_include_directories(orphaned_conn_test PRIVATE
    ${PROJECT_SOURCE_DIR}/config
    ${PROJECT_SOURCE_DIR}/../close_race/config
    ${PROJECT_SOURCE_DIR}/fakes
    ${PROJECT_SOURCE_DIR}
    ${BINDER_DIR}/inc
    ${CSP_ES_PATH}/include
    ${FP_PATH}/inc
    ${FP_CFG_DIR}
)
target_compile_options(orphaned_conn_test PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wno-unused-variable -Wno-unused-but-set-variable>)
target_link_libraries(orphaned_conn_test PRIVATE Catch2::Catch2WithMain)
catch_discover_tests(orphaned_conn_test)
