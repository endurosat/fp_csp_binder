/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fp_csp_binder_os.c  @brief Host unit test OS port: the UDP server thread is a fake-kernel task. */
#include "fp_csp_binder_port.h"
#include "fake_kernel.h"

csp_server_cfg_t udp_server_cfg = {
    .p_cfg_name    = "UDP/opts:CRC32",
    .backlog_cnt   = CSP_FP_UDP_BACKLOG_CNT,
    .listen_port   = CSP_FP_UDP_SERVER_PORT,
    .opts          = CSP_O_CRC32,
    .p_thread_name = "fp-udp-thread",
    .task_mon_id   = TASK_ID_UDP,
    .p_thread_func = &fp_csp_binder_rx_thread_func,
};

bool fp_csp_binder_os_start_thread(csp_server_cfg_t *const p_server_cfg)
{
    fk_task_create(FK_SERVER, p_server_cfg->p_thread_func, p_server_cfg);
    p_server_cfg->thread_started = true;
    return true;
}
