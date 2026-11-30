/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file close_race_scenario.h
 * @brief Close-race scenario: one client sends two FP requests over CSP from the same source port.
 *
 * Real code under test: fp_csp_binder_rx_thread_func() (FP UDP server task) and csp_route_work()
 * (CSP router task) with the real libcsp connection code. The fake kernel runs the two tasks.
 *
 *  t = 10 ms          request 1 arrives. The router makes connection X, the server reads and dispatches
 *                     it; the handler takes CLOSE_RACE_T_HANDLER_MS (1 ms with idle_ms = 0, else 0). The
 *                     server then waits up to idle_ms for the next packet on X
 *                     (csp_read(X, idle_ms), CSP_FP_UDP_IDLE_CLOSE_MS).
 *  t = t_req2         request 2 arrives on the same 4-tuple (src, sport, dport) as request 1.
 *  t = CLOSE_RACE_T_IDLE_CLOSE_MS(idle_ms)
 *                     the read of the server times out: the server closes X.
 *
 * With t_req2 = CLOSE_RACE_T_IDLE_CLOSE_MS(idle_ms) both tasks become ready on the same tick. "order"
 * selects which task runs first, and preempt_at selects the OS call of that task at which the other task
 * takes the CPU (0 = no preemption).
 */

#ifndef CLOSE_RACE_SCENARIO_H
#define CLOSE_RACE_SCENARIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLOSE_RACE_T_REQ1_MS (10U)

/** @brief Time that the handler of request 1 takes. With an idle wait of 0 it takes 1 ms, so that the server's close
 *  and the arrival of request 2 fall on the same tick with both tasks ready (with 0 ms both requests would arrive
 *  before the server runs, and the router would queue both before any close). */
#define CLOSE_RACE_T_HANDLER_MS(idle_ms) (((idle_ms) == 0U) ? 1U : 0U)

/** @brief Time at which the server read times out after request 1, for an idle wait of idle_ms */
#define CLOSE_RACE_T_IDLE_CLOSE_MS(idle_ms) (CLOSE_RACE_T_REQ1_MS + CLOSE_RACE_T_HANDLER_MS(idle_ms) + (idle_ms))

typedef enum
{
    CLOSE_RACE_ROUTER_FIRST = 0, /**< the router routes request 2; the server preempts it */
    CLOSE_RACE_SERVER_FIRST = 1  /**< the server closes the idle connection; the router preempts it */
} close_race_order_t;

typedef struct
{
    int         served[8];      /**< request ids that the FP server dispatched, in order */
    int         n_served;       /**< number of dispatched requests */
    int         buffers_in_use; /**< CSP buffers that are not back in the pool at the end */
    int         open_conns;     /**< connections that are still open at the end */
    bool        preempted;      /**< the scripted preemption happened */
    const char *p_trace;        /**< OS calls of both tasks from t_req2 (fake kernel trace) */
} close_race_result_t;

void close_race_run(uint32_t idle_ms, uint32_t t_req2_ms, close_race_order_t order, unsigned preempt_at,
                    close_race_result_t *p_res);

#ifdef __cplusplus
}
#endif

#endif /* CLOSE_RACE_SCENARIO_H */
