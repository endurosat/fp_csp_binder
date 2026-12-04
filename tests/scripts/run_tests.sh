#!/bin/bash
# SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
# SPDX-License-Identifier: LicenseRef-EnduroSat-1.0

##############################################################################
# run_tests.sh
#
# Runs the functional tests for fp_csp_binder and writes a JUnit report.
#
# Usage: ./run_tests.sh
#
# Environment variables:
#   BUILD_DIR: Base directory of the build (default: .); the tests run from
#              $BUILD_DIR/build, as build.sh builds them
#   JUNIT_REPORT: JUnit report to write (default: $BUILD_DIR/build/test-results.xml)
#   JUNIT_CLASSNAME: Class name of the test cases in the report (default:
#              functional.<name of the base directory>, e.g. functional.build-nordp)
#
# The report has one test case per test program and one per adversarial test
# (T1, T2, ...). It is also written when the script stops early: a missing build
# directory or test program is a failed test case.
##############################################################################

set -e
set -o pipefail

# Script directory
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="${BUILD_DIR:-.}/build"
JUNIT_REPORT="${JUNIT_REPORT:-$BUILD_DIR/test-results.xml}"
JUNIT_CLASSNAME="${JUNIT_CLASSNAME:-functional.$(basename "$(realpath -m "$BUILD_DIR/..")")}"

# Colors for output
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

##############################################################################
# JUnit report
##############################################################################

JUNIT_CASES=()
JUNIT_FAILURES=0
LOG_DIR="$(mktemp -d)"

# Text for an XML attribute: no colour codes or control characters, XML entities escaped
xml_attr() {
    printf '%s' "$1" | sed -e 's/\x1b\[[0-9;]*[A-Za-z]//g' | tr -d '\000-\010\013\014\016-\037' \
        | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g' -e 's/"/\&quot;/g' | tr '\n' ' '
}

# Contents of a file for a CDATA section: no colour codes or control characters, "]]>" split
xml_cdata_file() {
    sed -e 's/\x1b\[[0-9;]*[A-Za-z]//g' -e 's/]]>/]]]]><![CDATA[>/g' "$1" | tr -d '\000-\010\013\014\016-\037'
}

# junit_case <name> <seconds> [<failure message> [<file with the output>]]
# Adds a test case; it fails when a failure message is given.
junit_case() {
    local name="$1" seconds="$2" failure="${3:-}" output="${4:-}"
    local xml
    xml="    <testcase classname=\"$(xml_attr "$JUNIT_CLASSNAME")\" name=\"$(xml_attr "$name")\" time=\"$seconds\">"
    if [ -n "$failure" ]; then
        xml+=$'\n'"      <failure message=\"$(xml_attr "$failure")\"/>"
        JUNIT_FAILURES=$((JUNIT_FAILURES + 1))
    fi
    if [ -n "$output" ] && [ -s "$output" ]; then
        xml+=$'\n'"      <system-out><![CDATA[$(xml_cdata_file "$output")]]></system-out>"
    fi
    xml+=$'\n'"    </testcase>"
    JUNIT_CASES+=("$xml")
}

write_junit_report() {
    mkdir -p "$(dirname "$JUNIT_REPORT")"
    {
        echo '<?xml version="1.0" encoding="UTF-8"?>'
        echo "<testsuites tests=\"${#JUNIT_CASES[@]}\" failures=\"$JUNIT_FAILURES\">"
        echo "  <testsuite name=\"$(xml_attr "$JUNIT_CLASSNAME")\" tests=\"${#JUNIT_CASES[@]}\" failures=\"$JUNIT_FAILURES\">"
        local xml
        for xml in "${JUNIT_CASES[@]}"; do
            echo "$xml"
        done
        echo "  </testsuite>"
        echo "</testsuites>"
    } > "$JUNIT_REPORT"
    rm -rf "$LOG_DIR"
    echo "JUnit report: $JUNIT_REPORT (${#JUNIT_CASES[@]} test case(s), $JUNIT_FAILURES failed)"
}
trap write_junit_report EXIT

# run_program <log file> <program>: runs the program, shows its output and keeps it in the
# log file. Sets PROGRAM_SECONDS; returns the program's exit status.
run_program() {
    local log="$1" start rc=0
    shift
    start=$(date +%s.%N)
    "$@" 2>&1 | tee "$log" || rc=$?
    PROGRAM_SECONDS=$(awk -v s="$start" -v e="$(date +%s.%N)" 'BEGIN { printf "%.3f", e - s }')
    return $rc
}

echo -e "${GREEN}=== Running FP CSP Binder Functional Tests ===${NC}"
echo "Build directory: $BUILD_DIR"
echo "JUnit report: $JUNIT_REPORT"

# Check if build directory exists
if [ ! -d "$BUILD_DIR" ]; then
    echo -e "${RED}Error: Build directory not found: $BUILD_DIR${NC}"
    echo "Please run ./build.sh first"
    junit_case "build directory" 0 "Build directory not found: $BUILD_DIR"
    exit 1
fi

# Check if executables exist; each missing one is a failed test case
MISSING=0
for program in fp_server fp_client fp_adversarial; do
    if [ ! -f "$BUILD_DIR/projects/$program/$program" ]; then
        echo -e "${RED}Error: $program executable not found${NC}"
        junit_case "$program executable" 0 "$program executable not found: $BUILD_DIR/projects/$program/$program"
        MISSING=1
    fi
done
if [ $MISSING -ne 0 ]; then
    exit 1
fi

##############################################################################
# Test 1: Compilation Test
##############################################################################

echo -e "\n${YELLOW}=== Test 1: Compilation Test ===${NC}"
echo "Verifying that all components compile together..."

# Run the client (which tests initialization)
echo -e "\n${YELLOW}Running FP Client (compilation test)...${NC}"
if run_program "$LOG_DIR/fp_client.log" "$BUILD_DIR/projects/fp_client/fp_client"; then
    echo -e "${GREEN}✓ Compilation test PASSED${NC}"
    COMPILATION_TEST_PASSED=1
    junit_case "fp_client initialisation" "$PROGRAM_SECONDS" "" "$LOG_DIR/fp_client.log"
else
    rc=$?
    echo -e "${RED}✗ Compilation test FAILED${NC}"
    COMPILATION_TEST_PASSED=0
    junit_case "fp_client initialisation" "$PROGRAM_SECONDS" "fp_client exited with status $rc" "$LOG_DIR/fp_client.log"
fi

##############################################################################
# Test 2: Adversarial (client-path hardening)
##############################################################################

echo -e "\n${YELLOW}=== Test 2: Adversarial (T1 sync spoof / F1, T2 sync DoS / F2, T3 async spoof / F1, T4 sync close, T5 async close, T6 server alive indication, T7 async callbacks outside the lock, T8 async stray frame, T9 stale pending packet, T10 close with a parked response) ===${NC}"
ADV_LOG="$LOG_DIR/fp_adversarial.log"
if run_program "$ADV_LOG" "$BUILD_DIR/projects/fp_adversarial/fp_adversarial"; then
    echo -e "${GREEN}✓ Adversarial test PASSED${NC}"
    ADVERSARIAL_TEST_PASSED=1
    junit_case "fp_adversarial" "$PROGRAM_SECONDS" "" "$ADV_LOG"
else
    rc=$?
    echo -e "${RED}✗ Adversarial test FAILED${NC}"
    ADVERSARIAL_TEST_PASSED=0
    junit_case "fp_adversarial" "$PROGRAM_SECONDS" "fp_adversarial exited with status $rc" "$ADV_LOG"
fi

# One test case per adversarial test: fp_adversarial prints "[ADV] === <name> ===" when a test
# starts and "[ADV] <name> PASS" when it passes. A test that started without a PASS line failed.
while IFS= read -r name; do
    case_log="$LOG_DIR/adv_case.log"
    awk -v header="[ADV] === $name ===" '
        $0 == header { on = 1; print; next }
        on && index($0, "[ADV] === ") == 1 { exit }
        on { print }' "$ADV_LOG" > "$case_log"
    if grep -qxF "[ADV] $name PASS" "$case_log"; then
        junit_case "fp_adversarial $name" 0 "" "$case_log"
    else
        reason="$(grep -F "[ADV] $name " "$case_log" | grep -v -F "[ADV] $name: " | head -n 1 || true)"
        junit_case "fp_adversarial $name" 0 "${reason:-no PASS line for $name}" "$case_log"
    fi
done < <(sed -n 's/^\[ADV\] === \(.*\) ===$/\1/p' "$ADV_LOG")

##############################################################################
# Summary
##############################################################################

echo -e "\n${GREEN}=== Test Summary ===${NC}"

if [ $COMPILATION_TEST_PASSED -eq 1 ] && [ $ADVERSARIAL_TEST_PASSED -eq 1 ]; then
    echo -e "${GREEN}✓ All tests PASSED${NC}"
    exit 0
else
    echo -e "${RED}✗ Some tests FAILED${NC}"
    exit 1
fi

