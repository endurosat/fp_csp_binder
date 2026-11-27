/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file fp_csp_binder_cfg.h
 * @brief Host unit test configuration of fp_csp_binder: the UDP server (port 12, CRC32) as the
 *        configuration template has it, no RDP server.
 */
#ifndef FP_CSP_BINDER_CFG_H
#define FP_CSP_BINDER_CFG_H

#include "csp_service_cfg.h"

#define ENABLE_UDP_THREAD

#define FS_MAX_CSP_BUF_SZ_BYTES (CSP_SERVICE_CFG_BUFFER_SZ)
#define CSP_FP_UDP_SERVER_PORT  (12)
#define CSP_FP_UDP_BACKLOG_CNT  (5)

/* The idle wait of each run: close_race_run() sets it before it starts the server */
#include <stdint.h>
extern uint32_t close_race_idle_close_ms;
#define CSP_FP_UDP_IDLE_CLOSE_MS (close_race_idle_close_ms)

#define TASK_ID_UDP (0)
#define TASK_ID_RDP (1)

#define TASK_MONITOR_INIT(task_id)
#define TASK_MONITOR_START(task_id, p_thread_hnd)
#define TASK_MONITOR_ALIVE_INDICATION(task_id)

#define FP_CSP_BINDER_INIT_LOGGER
#define FP_CSP_BINDER_PRE_REQUEST_HOOK(timeout) (FP_CMD_STATUS_NOERROR)

#endif /* FP_CSP_BINDER_CFG_H */
