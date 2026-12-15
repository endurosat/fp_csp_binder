# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [3.0.1] - 2026-12-15

### Added

- Host unit test `tests/orphaned_conn` (Catch2): the real request functions and session callbacks
  with a fake fp, which refuses the request and closes its session at once, defers the close or
  drops it. No connection may stay open and none may be closed twice. `run_close_race_test.sh`
  builds and runs it with the close race test.

### Changed

- The functional tests clone fp 2.0.0 by default (`FP_VERSION`), and the adversarial tests send
  their requests with `fp_disp_client_send_req_bounded` and the size of the response buffer: fp
  2.0.0 refuses a synchronous request without one. The binder itself still works with fp 1.5.1
  or later.

### Fixed

- A broadcast that the node has no handler for no longer logs `dispatch failed` as an error:
  every node gets every broadcast on the bus.
- A client request that fp refuses after the binder opened its CSP connection no longer leaves the
  connection open when fp could not close the request's session before it returned (its session lock
  could not be taken). The session close is the only place that closed the connection, and it finds
  the connection through the caller's parameters, which the caller owns again once the request
  returns: fp up to 1.5.1 drops such a close, and later fp retries it without the parameters.
  `fp_csp_binder_req_sync()` and `fp_csp_binder_req_async()` now close the connection of a refused
  request themselves when it is still open, with a warning trace. A caller that passes its parameters
  to fp directly, not through these functions, is not covered.

## [3.0.0] - 2026-11-30

### Added

- `CSP_FP_UDP_IDLE_CLOSE_MS` and `CSP_FP_RDP_IDLE_CLOSE_MS` in `fp_csp_binder_cfg.h`: the time a
  server thread keeps a connection open after its last packet (before, a fixed 50 ms). The default
  is 50, also for a configuration copied from an earlier template. With 0, a request on another
  connection no longer waits for the previous connection's idle time. For RDP, csp-es raises a value
  other than 0 to the RDP connection timeout, so only 0 changes the wait there. The close race test
  also runs with 0.
- `CSP_FP_UDP_CONN_LESS` in `fp_csp_binder_cfg.h` (off in the template): the UDP server thread
  serves FP requests without connections. It reads each request from a connectionless socket and
  answers it with the header a connection gives the reply (source port `CSP_FP_UDP_SERVER_PORT`, the
  request's source as destination, the request's priority and flags), so clients that match a reply
  on its source port work as before; a request to the broadcast address is answered from the address
  of the outgoing interface. No request waits for the idle time of another. A reply sent while its
  request is in dispatch, from any task, goes to the request's sender; a reply sent after the handler
  returned goes to the sender of the request in dispatch at that time, or is dropped when there is
  none. A short lock (`FP_CSP_BINDER_OS_LOCK()` and `FP_CSP_BINDER_OS_UNLOCK()`, new in the OS port
  templates and needed with this option) keeps a reply from reading a half-written request header.
  An RDP packet on the UDP server port is dropped with an error trace.
- Functional test T11: the header of the UDP server's reply, with a fixed and with a new source
  port. Functional test T12: the connectionless server does not dispatch a packet with the RDP
  flag on its port. The functional tests also run with the connectionless UDP server
  (`FP_CSP_BINDER_TEST_UDP_CONN_LESS`).
- Host unit test `tests/close_race` (Catch2): the real server loop and the real csp-es router and
  connection code on a fake kernel, which puts the server's idle close at each step of the router's
  delivery of a new request. The request must be dispatched exactly once.
- The functional tests also run without the RDP server thread (`FP_CSP_BINDER_TEST_RDP=OFF`), and
  the initialisation test checks that the task monitor is initialised only for the enabled threads.

### Changed

- **Breaking:** requires csp-es 1.5.0 or later. The server threads close an idle connection with
  `csp_close_if_idle()`.
- The configuration template enables only the UDP server thread. Define `ENABLE_RDP_THREAD` if a
  client sends FP requests over RDP. Projects that copied an earlier template keep RDP as before.
- `TASK_MONITOR_INIT` is called only for an enabled server thread, and `TASK_ID_RDP` is needed only
  with RDP. Before, a project without RDP initialised a monitor for a thread that never starts.

### Fixed

- A request that arrives just after the server's 50 ms read timed out is no longer discarded. The
  server thread closes an idle connection only when no request waits in it, and otherwise reads on.
  With csp-es 1.5.0, which gives a request that arrives during the close to a new connection, a
  client that sends from the same source port no longer loses requests at the idle close.

## [2.0.0] - 2026-11-20

### Added

- Asynchronous pools free a slot in fp's release handler (`fp_dispatch_info_t::p_on_released`),
  which runs after the connection is closed; the README example shows the pattern. Freeing a slot
  in the response handler is no longer correct: the binder can still be using the slot's
  connection parameters at that point.
- Functional test T4: a synchronous request must close its CSP connection exactly once.
- Functional test T5: an asynchronous request's connection is closed exactly once after the
  callback, and only then is `p_active_conn` cleared (reply and timeout cases).
- Functional test T6: a server thread reports to the task monitor after each packet of a
  continuous stream of requests on one connection.
- Asynchronous responses are delivered without the client-session lock: the session tracking
  callback only reads a response and parks it (`p_pending_pkt`), and the new `p_deliver`
  callback dispatches it after the lock is released. Response handlers and release handlers can
  then take application locks and send FP requests. The CSP connection is closed only in the
  session close callback.
- Functional test T7: the response handler and the release handler of an asynchronous request
  run without the client-session lock, and the release handler runs once, after the connection
  is closed (reply and timeout cases).
- Functional test T8: during an asynchronous request, a stray frame from the addressed node with a
  wrong command ID is dropped and freed, the request stays open, and the real reply is delivered
  once.
- The session open callback clears `p_pending_pkt`. A caller that passes its
  `fp_csp_binder_params_t` to fp directly, not through `fp_csp_binder_req_sync` or
  `fp_csp_binder_req_async`, does not have to initialise the field: the session close no longer
  frees whatever it held.
- Functional test T9: a synchronous request whose parameters are set field by field, with
  `p_pending_pkt` left stale, does not have that pointer freed by the session close.
- Functional test T10: a session closed while a response is still parked frees that response once
  and closes its connection once.

### Changed

- **Breaking:** requires fp 1.5.1 or later. fp 1.5.0 added the session `p_deliver` callback and
  the release handler; fp 1.5.1 stops a stray response from counting as delivered. The
  `fp_csp_binder_params_t` struct gains the `p_pending_pkt` field, so code that uses it must be
  rebuilt.

### Fixed

- The server threads now report to the task monitor after each handled packet. Before, a thread
  reported only between connections, so a peer that sent a request in each 50 ms read timeout
  stopped the reports of a thread that worked, and the task monitor of the host project reset the system.
- The synchronous client path no longer closes its CSP connection twice: it now
  clears the connection pointer after closing, so the session close handler skips it.
- README: the asynchronous pool example treated a slot as free as soon as the callback
  cleared `in_use`. A slot reused before the binder had closed its connection lost that
  connection, which then stayed open. The example now frees a slot in fp's release handler,
  which runs after the connection is closed. Applications that copied the old pool pattern
  should do the same.
- An asynchronous request no longer ends on a stray frame from the addressed node whose command
  ID matches no request. The binder used to close the request on such a frame, drop the real
  reply and never call the response handler; with fp 1.5.1 the request stays open and the
  real reply is delivered.
- The request/response trace labelled every transmitted frame as a response, including
  this node's own requests. Each RX and TX line now shows `req`, `resp` or `bcast`, read
  from the frame's FP header.

## [1.1.0] - 2026-10-21

### Added

- First public release, source-available under the EnduroSat Software License v1.0.
  Earlier versions were released internally only.
- FP request/response handling over CSP, with UDP and RDP server threads and
  synchronous and asynchronous client paths.
- Platform-neutral templates for the OS port (CMSIS-RTOS2, FreeRTOS) and for the
  configuration headers the host project provides.
- Client-path hardening: responses are accepted only from the addressed node,
  and the synchronous wait is bounded by the request timeout.
- Functional tests on Linux: an initialisation test, and adversarial tests over
  the CSP loopback interface that inject spoofed and stray frames. The tests fetch
  `csp-es` and `fp` from their public GitHub repositories at pinned versions.
