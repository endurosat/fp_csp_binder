/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file test_close_race.cpp
 * @brief A CSP request that arrives while the FP server closes the idle connection is lost.
 *
 * The FP UDP server reads a connection until its idle wait passes with no packet and then closes it. The
 * CSP router finds the open connection of a request and then puts the request into its queue.
 * There is no lock between the two steps of the router and the close. The tests put the close
 * (or the routing) at each OS call of the other task and check that the FP server dispatches
 * both requests exactly once and that no CSP buffer stays in use.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>

#include "close_race_scenario.h"

namespace
{
std::string served_list(const close_race_result_t &res)
{
    std::string text;

    for (int i = 0; i < res.n_served; i++)
    {
        text += (i == 0) ? "" : ",";
        text += std::to_string(res.served[i]);
    }

    return text;
}

const char *order_name(close_race_order_t order)
{
    return (order == CLOSE_RACE_ROUTER_FIRST) ? "router routes request 2, server preempts it"
                                       : "server closes the idle connection, router preempts it";
}

/* The task whose OS call comes first in the trace of the race tick: "router", "server" or "" */
std::string first_task(const close_race_result_t &res)
{
    const std::string trace = (res.p_trace != nullptr) ? res.p_trace : "";
    const size_t      r     = trace.find(" router: ");
    const size_t      s     = trace.find(" server: ");

    if ((r == std::string::npos) && (s == std::string::npos))
    {
        return "";
    }

    return (r < s) ? "router" : "server";
}
} // namespace

TEST_CASE("requests with no race are served", "[close_race]")
{
    close_race_result_t res{};

    SECTION("request 2 before the idle close (same connection)")
    {
        close_race_run(50U, CLOSE_RACE_T_REQ1_MS + 30U, CLOSE_RACE_ROUTER_FIRST, 0U, &res);
        CHECK(served_list(res) == "1,2");
        CHECK(res.buffers_in_use == 0);
        CHECK(res.open_conns == 0);
    }

    SECTION("request 2 after the idle close (new connection)")
    {
        close_race_run(50U, CLOSE_RACE_T_IDLE_CLOSE_MS(50U) + 40U, CLOSE_RACE_ROUTER_FIRST, 0U, &res);
        CHECK(served_list(res) == "1,2");
        CHECK(res.buffers_in_use == 0);
        CHECK(res.open_conns == 0);
    }
}

TEST_CASE("with no idle wait, a request after the close is served on a new connection", "[close_race]")
{
    close_race_result_t res{};
    close_race_run(0U, CLOSE_RACE_T_REQ1_MS + 5U, CLOSE_RACE_ROUTER_FIRST, 0U, &res);
    CHECK(served_list(res) == "1,2");
    CHECK(res.buffers_in_use == 0);
    CHECK(res.open_conns == 0);
}

TEST_CASE("a request that arrives at the idle close of the FP server is not lost", "[close_race]")
{
    const uint32_t idle_ms = GENERATE(50U, 0U);
    int            checked = 0;

    INFO("idle wait: " << idle_ms << " ms");

    for (close_race_order_t order : { CLOSE_RACE_ROUTER_FIRST, CLOSE_RACE_SERVER_FIRST })
    {
        int checked_order = 0;

        for (unsigned preempt_at = 0U; preempt_at <= 16U; preempt_at++)
        {
            close_race_result_t res{};
            close_race_run(idle_ms, CLOSE_RACE_T_IDLE_CLOSE_MS(idle_ms), order, preempt_at, &res);

            if ((preempt_at > 0U) && !res.preempted)
            {
                break; /* the first task blocked before this OS call: no new interleaving */
            }

            checked++;
            checked_order++;
            INFO("interleaving: " << order_name(order) << " at its OS call " << preempt_at << " (0 = no preemption)");
            INFO("OS calls from the race tick:\n" << res.p_trace);
            // Both tasks must be ready on the race tick, and the chosen one must run first: otherwise this order
            // checks nothing that the other order does not
            CHECK(first_task(res) == ((order == CLOSE_RACE_ROUTER_FIRST) ? "router" : "server"));
            CHECK(served_list(res) == "1,2");
            CHECK(res.buffers_in_use == 0);
            CHECK(res.open_conns == 0);
        }

        INFO("order: " << order_name(order));
        CHECK(checked_order >= 3);
    }

    CHECK(checked >= 6);
}
