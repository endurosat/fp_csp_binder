/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file orphaned_conn_scenario.c  @brief Orphaned connection scenario runner. See orphaned_conn_scenario.h. */

#include "orphaned_conn_scenario.h"

#include <string.h>

#include "fake_csp.h"
#include "fake_fp.h"
#include "fp_csp_binder.h"

static orphan_close_t         close_mode;
static fp_cmd_status_t        fp_status;
static fp_disp_session_base_t session;

/* What fp_disp_client_send_req_*() does with the session, as far as the binder's callbacks see it */
static fp_cmd_status_t fake_fp_request(fp_dispatch_info_t *p_disp_ctx)
{
    const fp_user_session_callbacks_t *p_callbacks = fake_fp_callbacks();

    memset(&session, 0, sizeof(session));
    session.p_comm_params = p_disp_ctx->p_comm_params;

    if (!p_callbacks->p_open(&session))
    {
        return FP_CMD_STATUS_NO_MEM;
    }

    switch (close_mode)
    {
        case ORPHAN_CLOSE_NOW:
            p_callbacks->p_close(&session);
            break;

        case ORPHAN_CLOSE_DEFERRED:
            // the caller owns its comm params again once the request returns: fp drops them from the session
            session.p_comm_params = NULL;
            break;

        case ORPHAN_CLOSE_DROPPED:
        case ORPHAN_SESSION_KEPT:
        default:
            break;
    }

    return fp_status;
}

static fp_cmd_status_t fake_req_sync(fp_dispatch_info_t *p_disp_ctx, const fp_frame_type_t frame_type,
                                     void *p_request_data, void *p_resp, const uint32_t timeout)
{
    (void)frame_type;
    (void)p_request_data;
    (void)p_resp;
    (void)timeout;
    return fake_fp_request(p_disp_ctx);
}

static fp_cmd_status_t fake_req_async(fp_dispatch_info_t *p_disp_ctx, const fp_frame_type_t frame_type,
                                      void *p_request_data, fp_generic_response_handler_t p_resp_handler,
                                      const uint32_t timeout)
{
    (void)frame_type;
    (void)p_request_data;
    (void)p_resp_handler;
    (void)timeout;
    return fake_fp_request(p_disp_ctx);
}

orphan_result_t orphan_run(orphan_req_t req, orphan_close_t mode, int status)
{
    static fp_dispatch_sys_context_t sys_ctx;

    orphan_result_t        result     = { 0 };
    fp_csp_binder_params_t csp_params = { .dest = 3, .dport = 10, .timeout = 100 };
    fp_dispatch_info_t     disp_ctx   = { 0 };
    uint8_t                request[8] = { 0 };

    fake_csp_reset();
    fp_csp_binder_register_callbacks(&sys_ctx);

    close_mode = mode;
    fp_status  = (fp_cmd_status_t)status;

    if (ORPHAN_REQ_SYNC == req)
    {
        uint8_t resp[8];
        result.req_status = fp_csp_binder_req_sync(FP_FRAME_TYPE_REQ, &csp_params, &fake_req_sync, &disp_ctx,
                                                   request, resp, 100U);
    }
    else
    {
        result.req_status = fp_csp_binder_req_async(FP_FRAME_TYPE_REQ, &csp_params, &fake_req_async, &disp_ctx,
                                                    request, NULL, 100U);
    }

    result.open_conns_after_return = fake_csp_open_conn_cnt();
    result.active_conn_cleared     = (NULL == csp_params.p_active_conn);

    // the caller reuses its params for the next request, which resets the binder's fields
    memset(&csp_params, 0, sizeof(csp_params));

    if (ORPHAN_CLOSE_DEFERRED == close_mode)
    {
        // the session tracker's retry of the close takes the lock now
        fake_fp_callbacks()->p_close(&session);
    }

    result.open_conns_after_close = fake_csp_open_conn_cnt();
    result.double_closes          = fake_csp_double_close_cnt();

    return result;
}
