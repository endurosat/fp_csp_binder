/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file orphaned_conn_scenario.h
 *  @brief Runs one client request through fp_csp_binder_req_sync() or fp_csp_binder_req_async() with a fake fp
 *  request function. The fake opens a session through the binder's p_open (which connects), then returns the
 *  given status and closes the session as fp does when its session lock can or cannot be taken.
 */
#ifndef ORPHANED_CONN_SCENARIO_H
#define ORPHANED_CONN_SCENARIO_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    ORPHAN_REQ_SYNC,
    ORPHAN_REQ_ASYNC
} orphan_req_t;

/** @brief What fp does with the session before the request function returns */
typedef enum
{
    ORPHAN_CLOSE_NOW,      /**< the close takes the session lock: p_close runs before the request returns */
    ORPHAN_CLOSE_DEFERRED, /**< fp after 1.5.1: the close cannot take the lock, so the session tracker retries it
                                after the request returned, and p_close gets p_comm_params as NULL */
    ORPHAN_CLOSE_DROPPED,  /**< fp up to 1.5.1: the close cannot take the lock and is dropped, p_close never runs */
    ORPHAN_SESSION_KEPT    /**< an accepted asynchronous request: the session keeps the connection */
} orphan_close_t;

typedef struct
{
    int  req_status;              /**< what the binder request function returned */
    int  open_conns_after_return; /**< connections still open when the request function returned */
    bool active_conn_cleared;     /**< p_active_conn of the caller's params is NULL after the return */
    int  open_conns_after_close;  /**< connections still open after fp's deferred close (if any) ran */
    int  double_closes;           /**< csp_close() calls on a connection that was already closed */
} orphan_result_t;

/** @param fp_status the status the fake fp request function returns (an fp_cmd_status_t value) */
orphan_result_t orphan_run(orphan_req_t req, orphan_close_t close_mode, int fp_status);

#ifdef __cplusplus
}
#endif

#endif /* ORPHANED_CONN_SCENARIO_H */
