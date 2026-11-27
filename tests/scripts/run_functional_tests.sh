#!/bin/bash
# SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
# SPDX-License-Identifier: LicenseRef-EnduroSat-1.0

##############################################################################
# run_functional_tests.sh
#
# Main test runner that orchestrates the entire test pipeline:
# 1. Setup environment (clone dependencies)
# 2. Build all components
# 3. Run functional tests
# 4. Build and run them again without the RDP server thread
# 5. Run the close race host test (tests/close_race)
#
# Usage: ./run_functional_tests.sh [--deps-dir <path>] [--build-dir <path>]
#
# Environment variables:
#   DEPS_DIR: Dependencies directory (default: ./deps)
#   BUILD_DIR: Build directory (default: ./build)
##############################################################################

set -e

# Script directory
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEPS_DIR="${DEPS_DIR:-.}/deps"
BUILD_DIR="${BUILD_DIR:-.}/build"

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

echo -e "${BLUE}"
echo "╔════════════════════════════════════════════════════════════╗"
echo "║   FP CSP Binder Functional Test Suite                      ║"
echo "╚════════════════════════════════════════════════════════════╝"
echo -e "${NC}"

echo "Dependencies directory: $DEPS_DIR"
echo "Build directory: $BUILD_DIR"

##############################################################################
# Step 1: Setup Environment
##############################################################################

echo -e "\n${BLUE}Step 1: Setting up environment...${NC}"
if bash "$SCRIPT_DIR/setup_environment.sh" "$DEPS_DIR"; then
    echo -e "${GREEN}✓ Environment setup complete${NC}"
else
    echo -e "${RED}✗ Environment setup failed${NC}"
    exit 1
fi

##############################################################################
# Step 2: Build
##############################################################################

echo -e "\n${BLUE}Step 2: Building components...${NC}"
if BUILD_DIR="$BUILD_DIR" DEPS_DIR="$DEPS_DIR" bash "$SCRIPT_DIR/build.sh"; then
    echo -e "${GREEN}✓ Build complete${NC}"
else
    echo -e "${RED}✗ Build failed${NC}"
    exit 1
fi

##############################################################################
# Step 3: Run Tests
##############################################################################

echo -e "\n${BLUE}Step 3: Running functional tests...${NC}"
if BUILD_DIR="$BUILD_DIR" bash "$SCRIPT_DIR/run_tests.sh"; then
    echo -e "${GREEN}✓ Tests passed${NC}"
else
    echo -e "${RED}✗ Tests failed${NC}"
    exit 1
fi

##############################################################################
# Step 4: Build and run without the RDP server thread
##############################################################################

# The configuration template enables only the UDP thread, so test that build as well
echo -e "\n${BLUE}Step 4: Building and running without the RDP server thread...${NC}"
if TEST_RDP=OFF BUILD_DIR="$BUILD_DIR-nordp" DEPS_DIR="$DEPS_DIR" bash "$SCRIPT_DIR/build.sh" \
    && BUILD_DIR="$BUILD_DIR-nordp" bash "$SCRIPT_DIR/run_tests.sh"; then
    echo -e "${GREEN}✓ Tests without RDP passed${NC}"
else
    echo -e "${RED}✗ Tests without RDP failed${NC}"
    exit 1
fi

##############################################################################
# Step 5: Host test of the idle close against the CSP router
##############################################################################

echo -e "\n${BLUE}Step 5: Running the close race host test...${NC}"
if BUILD_DIR="$BUILD_DIR" DEPS_DIR="$DEPS_DIR" bash "$SCRIPT_DIR/run_close_race_test.sh"; then
    echo -e "${GREEN}✓ Close race test passed${NC}"
else
    echo -e "${RED}✗ Close race test failed${NC}"
    exit 1
fi

##############################################################################
# Final Summary
##############################################################################

echo -e "\n${BLUE}"
echo "╔════════════════════════════════════════════════════════════╗"
echo "║   All tests completed successfully!                        ║"
echo "╚════════════════════════════════════════════════════════════╝"
echo -e "${NC}"

exit 0

