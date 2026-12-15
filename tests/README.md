# FP CSP Binder Functional Tests

This directory contains the functional tests of `fp_csp_binder` on Linux: a POSIX configuration of
the library, the test programs, and the scripts that fetch the dependencies, build and run them.

## Quick Start

### Run All Tests (Recommended)

```bash
cd tests/scripts
./run_functional_tests.sh
```

This script will:
1. Clone the dependencies [csp-es](https://github.com/endurosat/csp-es) and
   [fp](https://github.com/endurosat/fp) at pinned release tags, and check for libzmq and pthread
2. Create the fp configuration files in `config/fp/` from fp's templates
3. Build the library and the test programs
4. Run the tests
5. Build and run the tests again without the RDP server thread, as the configuration template has it
6. Build and run the tests again with the connectionless UDP server (`CSP_FP_UDP_CONN_LESS`)
7. Build and run the close race host test (`close_race/`)

### Manual Steps

If you prefer to run steps individually:

```bash
# Step 1: Setup environment (clone dependencies, create the fp configuration)
cd tests/scripts
./setup_environment.sh

# Step 2: Build
./build.sh

# Step 3: Run tests
./run_tests.sh

# Step 4: Build and run the close race host test
./run_close_race_test.sh

# Step 5: Cleanup (optional): removes the build directories (including the no-RDP, connectionless
# and close race builds); --all also removes the dependencies
./cleanup.sh
```

## Directory Structure

```
tests/
├── README.md                          # This file
├── CMakeLists.txt                     # Test build configuration (FP_CSP_BINDER_TEST_RDP=OFF: no RDP thread; FP_CSP_BINDER_TEST_UDP_CONN_LESS=ON: connectionless UDP server)
├── close_race/                        # Host unit test of the idle close against the CSP router (Catch2)
├── orphaned_conn/                     # Host unit test: a refused client request does not leak its connection (Catch2)
├── config/
│   ├── fp_csp_binder_cfg.h            # Linux test configuration (also defines the assertions)
│   ├── fp_csp_binder_os.h             # Linux OS port header (defines the logging macros)
│   ├── fp_csp_binder_os.c             # Linux OS port implementation (POSIX threads)
│   ├── csp_access.h                   # Includes the CSP API
│   ├── csp_service_cfg.h              # CSP buffer size for FP responses
│   └── fp/                            # fp configuration, created by setup_environment.sh
├── projects/
│   ├── fp_adversarial/                # Adversarial tests (spoofed and stray frames)
│   ├── fp_client/                     # Initialisation test
│   └── fp_server/                     # FP server example (built, not run by run_tests.sh)
└── scripts/
    ├── run_functional_tests.sh        # Runs setup, build and tests
    ├── setup_environment.sh           # Clones dependencies, creates config/fp/
    ├── create_fp_config_user.sh       # Writes the POSIX fp_config_user.c (called by setup)
    ├── build.sh                       # Configures and builds with CMake
    ├── run_tests.sh                   # Runs the tests
    ├── run_close_race_test.sh         # Builds and runs the close race host test
    └── cleanup.sh                     # Removes the build directories, including the no-RDP, connectionless and close race builds (and the dependencies with --all)
```

## Test Configuration

### Linux OS Port (`config/fp_csp_binder_os.*`)

- **POSIX pthreads** for the server threads
- **Logging** to stdout/stderr with `fprintf`
- **No-op pre-request hook**
- **Stack size**: 8 KiB per thread

### Test Configuration (`config/fp_csp_binder_cfg.h`)

- **UDP thread**: enabled on port 12, with connections; the build with
  `-DFP_CSP_BINDER_TEST_UDP_CONN_LESS=ON` (`TEST_UDP_CONN_LESS=ON ./build.sh`) makes it connectionless
- **RDP thread**: enabled on port 13; the build with `-DFP_CSP_BINDER_TEST_RDP=OFF`
  (`TEST_RDP=OFF ./build.sh`) leaves it out
- **Buffer size**: `CSP_SERVICE_CFG_BUFFER_SZ` (1024 bytes) from `config/csp_service_cfg.h`
- **Task monitoring**: no task monitor; the init and the alive indication call test hooks (weak
  no-ops in `config/fp_csp_binder_os.c`; `fp_client` replaces the init hook, `fp_adversarial` the
  alive indication)

## Tests

### Test 1: Initialisation (`fp_client`)

Initialises CSP with a ZMQ interface, FP and the binder, and starts the binder's server threads.
It passes if every step succeeds and the task monitor is initialised once for each enabled server
thread and for no other. No FP request is sent.

### Test 2: Adversarial (`fp_adversarial`)

Runs an FP server and client in one process over the CSP loopback interface (no ZMQ proxy needed).
T1–T3 and T8 each inject one stray CSP frame while a request is waiting; T4, T5 and T7 check how
connections are closed and that the asynchronous callbacks run without the client-session lock;
T6 checks the alive indications of a server thread; T9 and T10 check how the session close handles
the `p_pending_pkt` field; T11 checks the header of the UDP server's reply, and T12 an RDP packet
on the port of the connectionless UDP server:

- **T1, synchronous spoofing**: a frame from another node must not be accepted as the response.
- **T2, synchronous stray frame**: a frame with a wrong command ID must not end the wait; the
  request must still complete with `FP_CMD_STATUS_NOERROR`.
- **T3, asynchronous spoofing**: as T1, on the asynchronous path.
- **T4, synchronous close**: a synchronous request must close its connection exactly once. The
  test wraps `csp_connect`, `csp_accept` and `csp_close` (linker `--wrap`) and counts a close of
  a connection that is not open as a double close.
- **T5, asynchronous close** (T5a reply, T5b timeout): the callback runs while the connection is
  still open; afterwards the binder closes it exactly once and only then clears `p_active_conn`,
  within 500 ms. An application pool frees its slot in fp's release handler (see T7), not by
  checking this field.
- **T6, server alive indication**: 200 requests, 10 ms apart, on one connection keep the UDP server
  thread busy for 2 s (in its read loop with the 50 ms idle wait of the connection build, in its
  receive loop in the connectionless build). The thread must give
  the task monitor one alive indication per handled packet. The test counts the indications through
  the hook that `TASK_MONITOR_ALIVE_INDICATION` calls in `config/fp_csp_binder_cfg.h`. The server
  accepts one connection for the stream, or none in the connectionless build.
- **T7, asynchronous callbacks without the lock** (T7a reply, T7b timeout): the response handler
  and the release handler run without the client-session lock (a probe thread takes it while each
  handler waits), and the release handler runs once, after the connection is closed, with the
  request's connection parameters.
- **T8, asynchronous stray frame from the addressed node**: a frame from the server node with a
  wrong command ID is dropped and freed, the request stays open, and the real reply is then
  delivered exactly once. Needs fp 1.5.1 or later.
- **T9, synchronous request with a stale `p_pending_pkt`**: the request's parameters are set field
  by field, as a caller that bypasses `fp_csp_binder_req_sync` does, and `p_pending_pkt` points to a
  CSP buffer the test still owns. The session close must not free that buffer.
- **T10, session closed with a response still parked**: the test opens a client session through
  fp's session manager, parks a CSP buffer in `p_pending_pkt` and closes the session. The close must
  free the buffer once and close the connection once.
- **T11, reply header of the UDP server**: a raw CSP client sends two requests back to back on one
  connection (one source port) and one on a new connection (a new source port), with a
  priority that is not the default. Each reply must come from the server port 12 to the request's
  source port, with the request's priority and the CRC32 flag. It runs in all three builds, so the
  reply of the connectionless server is checked against the same expectations as a connection's.
  Client and server are both node 0 on the loopback interface, so T11 cannot tell a source address
  from a destination address; the hardware test checks the addresses.
- **T12, RDP packet on the connectionless UDP server port** (connectionless build only): a valid FP
  request with the RDP flag, sent to the UDP server port from a connectionless client port, must get
  no reply (the server drops it); the same request without the flag must be answered.

### Test 3: Close race (`close_race/`)

A host unit test with the real binder server loop and the real csp-es router and connection code;
a fake kernel (coroutines, virtual time, scripted preemption) replaces the OS. A client sends two
requests from the same source port. The second one arrives on the tick on which the server's read
times out after the idle wait (`CSP_FP_UDP_IDLE_CLOSE_MS`); the test runs with 50 ms and with 0, and
with 0 the handler of the first request takes 1 ms so that both tasks are ready on that tick. The
test puts the server's close at each OS call of the router, and the router's delivery at each OS
call of the server, and checks that the chosen task really runs first. The server must dispatch both requests exactly once, and no
CSP buffer or connection may stay in use. It needs Catch2 3: an installed one, or CMake fetches it
from GitHub at configure time, which needs network access.

### Test 4: Orphaned connection (`orphaned_conn/`)

A host unit test with the real client request functions (`fp_csp_binder_req_sync()`,
`fp_csp_binder_req_async()`) and session callbacks; fakes replace the CSP API and the fp session
manager. The fake fp request opens the session through the binder's `p_open`, which connects, and
refuses the request with `NO_MEM` or `SENDERR`. It then closes the session at once, defers the close
(fp after 1.5.1: the retry calls `p_close` without the caller's parameters) or drops it (fp up to
1.5.1). No connection may stay open and none may be closed twice; an accepted asynchronous request
keeps its connection for its session. The close race build includes this test
(`tests/close_race/CMakeLists.txt` adds the directory), so `run_close_race_test.sh` runs it and its
JUnit report lists its test cases.

## Test Reports

Each run writes a JUnit report beside its build, so CI can show every test case:

- `run_tests.sh` writes `$BUILD_DIR/build/test-results.xml` (or `$JUNIT_REPORT`): one test case
  for `fp_client`, one for the `fp_adversarial` program and one for each adversarial test (T1,
  T2, ...), with the program's output. The class name is `functional.<base directory>` (e.g.
  `functional.build-nordp`, or `$JUNIT_CLASSNAME`), so the three builds of
  `run_functional_tests.sh` stay apart. A missing build directory or test program is written as a
  failed test case before the script exits.
- `run_close_race_test.sh` writes `$BUILD_DIR/build-close-race/test-results.xml` (or
  `$JUNIT_REPORT`) with `ctest --output-junit`: one test case per Catch2 test case.

With `run_functional_tests.sh` the reports are `build/build/`, `build-nordp/build/`,
`build-connless/build/` and `build/build-close-race/` `test-results.xml`.

## Dependencies

The scripts clone:
- [`csp-es`](https://github.com/endurosat/csp-es): CSP library with ZMQ support
- [`fp`](https://github.com/endurosat/fp): Function Protocol service library

The close race test also needs [Catch2](https://github.com/catchorg/Catch2) 3. Its CMake build uses
an installed Catch2 3 (for example `catch2` on Debian or Ubuntu) and otherwise fetches v3.7.1 from
GitHub, so an offline machine needs it installed.

System dependencies (checked, not installed, by the scripts):
- `cmake` 3.20 or later, `make`; the close race test needs 3.21 or later (its JUnit report)
- `gcc`, `g++`: C and C++ compilers (the `fp` build requires C++)
- `git`, `ca-certificates`: to clone the dependencies over HTTPS
- `pkg-config`, `libzmq3-dev`: ZMQ library
- `libc6-dev`: POSIX pthread support

## Environment Variables

- `TEST_RDP`: `ON` (default) or `OFF`; `build.sh` builds without the RDP server thread with `OFF`.
- `TEST_UDP_CONN_LESS`: `OFF` (default) or `ON`; `build.sh` builds the UDP server connectionless
  with `ON`.
- `CSP_ES_VERSION`, `FP_VERSION`: release tags to clone (defaults: `1.5.0` and `2.0.0`). A
  dependency that is already cloned is reused, so remove the dependencies directory after changing
  a version.
- `DEPS_DIR`, `BUILD_DIR`: base directories for dependencies and build output (default: the current
  directory). `build.sh`, `run_tests.sh` and `cleanup.sh` use `$DEPS_DIR/deps` and
  `$BUILD_DIR/build`; `build.sh` and `run_close_race_test.sh` take the dependencies from
  `$DEPS_DIR/deps` or directly from `$DEPS_DIR`. `setup_environment.sh` takes the base directory as its
  first argument instead. `run_functional_tests.sh` passes `$DEPS_DIR/deps` and `$BUILD_DIR/build`
  on to them, so with it the dependencies end up in `deps/deps/` and the build in `build/build/`;
  the build without RDP goes to `build-nordp/build/`, the connectionless build to
  `build-connless/build/` and the close race test to
  `build/build-close-race/`. Run on its own, `run_close_race_test.sh` builds in
  `$BUILD_DIR/build-close-race`.

Example:
```bash
DEPS_DIR=$HOME/fp-deps BUILD_DIR=$HOME/fp-build ./run_functional_tests.sh
```

## Troubleshooting

### Build Fails with "CMake not found" or a CMake version error
Install CMake 3.21 or later (3.20 builds the functional tests, the close race test needs 3.21): `sudo apt-get install cmake`

### Build Fails with "ZMQ not found"
```bash
sudo apt-get install pkg-config libzmq3-dev
```

### Permission Denied on Scripts
Make scripts executable:
```bash
chmod +x tests/scripts/*.sh
```
