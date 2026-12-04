#!/bin/bash
# SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
# SPDX-License-Identifier: LicenseRef-EnduroSat-1.0

##############################################################################
# run_close_race_test.sh
#
# Builds and runs the host unit test in tests/close_race: a request that arrives
# while the FP server closes its idle connection must not be lost. It uses the
# dependencies that setup_environment.sh cloned and Catch2 3 (installed, or
# fetched from GitHub).
#
# Usage: ./run_close_race_test.sh
#
# Environment variables:
#   BUILD_DIR: Base directory of the build (default: .); the build goes to
#              $BUILD_DIR/build-close-race, beside build.sh's $BUILD_DIR/build
#   DEPS_DIR: Dependencies directory (default: ./deps); as in build.sh, the
#             dependencies are taken from $DEPS_DIR or from $DEPS_DIR/deps
#   JUNIT_REPORT: JUnit report that ctest writes, one test case per Catch2 test
#             case (default: $BUILD_DIR/build-close-race/test-results.xml).
#             ctest --output-junit needs CMake 3.21 or later.
##############################################################################

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
BUILD_DIR="${BUILD_DIR:-.}/build-close-race"
JUNIT_REPORT="${JUNIT_REPORT:-$BUILD_DIR/test-results.xml}"
DEPS_DIR="${DEPS_DIR:-.}"

# setup_environment.sh puts the dependencies in <its argument>/deps: run_functional_tests.sh
# ends up with deps/deps, the CI job with deps (same lookup as build.sh)
if [ ! -d "$DEPS_DIR/csp-es" ] && [ -d "$DEPS_DIR/deps/csp-es" ]; then
    DEPS_DIR="$DEPS_DIR/deps"
fi
DEPS_DIR="$(cd "$DEPS_DIR" 2>/dev/null && pwd)" || DEPS_DIR="$DEPS_DIR"

GREEN='\033[0;32m'
NC='\033[0m'

echo -e "${GREEN}=== Close race host test ===${NC}"
cmake -S "$PROJECT_ROOT/tests/close_race" -B "$BUILD_DIR" \
    -DCSP_ES_PATH="$DEPS_DIR/csp-es" \
    -DFP_PATH="$DEPS_DIR/fp" \
    -DFP_CFG_DIR="$PROJECT_ROOT/tests/config/fp"
cmake --build "$BUILD_DIR" -j"$(nproc)"
# ctest takes a relative --output-junit path from the test directory: make it absolute
mkdir -p "$(dirname "$JUNIT_REPORT")"
JUNIT_REPORT="$(cd "$(dirname "$JUNIT_REPORT")" && pwd)/$(basename "$JUNIT_REPORT")"
ctest --test-dir "$BUILD_DIR" --output-on-failure --output-junit "$JUNIT_REPORT"
echo "JUnit report: $JUNIT_REPORT"
