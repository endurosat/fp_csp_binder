/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fp_csp_binder_os.c  @brief OS port of the orphaned connection test: the server instance that the binder
 *  references; the test starts no thread */
#include "fp_csp_binder_port.h"

csp_server_cfg_t udp_server_cfg = {
    .p_cfg_name    = "UDP",
    .backlog_cnt   = CSP_FP_UDP_BACKLOG_CNT,
    .listen_port   = CSP_FP_UDP_SERVER_PORT,
    .opts          = 0,
    .p_thread_name = "fp-udp-thread",
    .task_mon_id   = TASK_ID_UDP,
    .p_thread_func = &fp_csp_binder_rx_thread_func,
};

bool fp_csp_binder_os_start_thread(csp_server_cfg_t *const p_server_cfg)
{
    (void)p_server_cfg;
    return false;
}
