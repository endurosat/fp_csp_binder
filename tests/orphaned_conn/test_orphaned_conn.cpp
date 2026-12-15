/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file test_orphaned_conn.cpp
 * @brief A client request that fp refuses after the binder's p_open connected must not leave the CSP connection
 *        open when fp cannot run the session close before the request returns. The binder's close handler finds
 *        the connection only through the caller's params, which the caller owns again once the request returns.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "fp_disp.h"
#include "orphaned_conn_scenario.h"

TEST_CASE("A refused request whose session close fp defers or drops does not leak its connection", "[orphaned_conn]")
{
    const orphan_req_t   req    = GENERATE(ORPHAN_REQ_SYNC, ORPHAN_REQ_ASYNC);
    const orphan_close_t mode   = GENERATE(ORPHAN_CLOSE_DEFERRED, ORPHAN_CLOSE_DROPPED);
    const int            status = GENERATE((int)FP_CMD_STATUS_NO_MEM, (int)FP_CMD_STATUS_SENDERR);

    CAPTURE(req, mode, status);

    const orphan_result_t res = orphan_run(req, mode, status);

    CHECK(status == res.req_status);
    CHECK(0 == res.open_conns_after_return);
    CHECK(res.active_conn_cleared);
    CHECK(0 == res.open_conns_after_close);
    CHECK(0 == res.double_closes);
}

TEST_CASE("A refused request whose session fp closes at once closes its connection once", "[orphaned_conn]")
{
    const orphan_req_t req = GENERATE(ORPHAN_REQ_SYNC, ORPHAN_REQ_ASYNC);

    CAPTURE(req);

    const orphan_result_t res = orphan_run(req, ORPHAN_CLOSE_NOW, (int)FP_CMD_STATUS_NO_MEM);

    CHECK(FP_CMD_STATUS_NO_MEM == res.req_status);
    CHECK(0 == res.open_conns_after_return);
    CHECK(0 == res.double_closes);
}

TEST_CASE("An accepted asynchronous request leaves its connection to its session", "[orphaned_conn]")
{
    const orphan_result_t res = orphan_run(ORPHAN_REQ_ASYNC, ORPHAN_SESSION_KEPT, (int)FP_CMD_STATUS_NOERROR);

    CHECK(FP_CMD_STATUS_NOERROR == res.req_status);
    CHECK(1 == res.open_conns_after_return);
    CHECK_FALSE(res.active_conn_cleared);
}
