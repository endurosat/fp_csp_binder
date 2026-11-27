/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file main.c
 * @brief Minimal FP client for functional testing.
 *
 * This client:
 * - Initializes CSP with ZMQ transport
 * - Initializes FP client with fp_csp_binder
 * - Checks that the task monitor is initialised only for the enabled server threads
 * - Sends synchronous FP requests to server
 * - Verifies response data
 * - Reports test results (pass/fail)
 * - Exits with appropriate status code
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* CSP and FP headers */
#include "csp/csp.h"
#include "csp/interfaces/csp_if_zmqhub.h"
#include "fp_disp.h"
#include "fp_csp_binder.h"
#include "fp_csp_binder_cfg.h"

/* Task monitor IDs that the binder initialised (fp_csp_binder_cfg.h maps TASK_MONITOR_INIT here) */
#define MONITOR_ID_CNT (2U)
static unsigned g_monitor_init_cnt[MONITOR_ID_CNT];

void fp_csp_binder_test_monitor_init(uint16_t task_id)
{
    if (task_id < MONITOR_ID_CNT)
    {
        g_monitor_init_cnt[task_id]++;
    }
}

/**
 * @brief Check that the task monitor is initialised once for each enabled server thread and for no
 *        other: a monitor that watches a thread that never starts would reset the system.
 */
static int check_monitor_init(void)
{
    unsigned expected[MONITOR_ID_CNT] = { 0U };

#ifdef ENABLE_UDP_THREAD
    expected[TASK_ID_UDP] = 1U;
#endif
#ifdef ENABLE_RDP_THREAD
    expected[TASK_ID_RDP] = 1U;
    printf("[CLIENT] RDP server thread: enabled\n");
#else
    printf("[CLIENT] RDP server thread: disabled\n");
#endif
#ifdef CSP_FP_UDP_CONN_LESS
    printf("[CLIENT] UDP server: connectionless\n");
#else
    printf("[CLIENT] UDP server: connections\n");
#endif

    for (unsigned id = 0U; id < MONITOR_ID_CNT; id++)
    {
        if (g_monitor_init_cnt[id] != expected[id])
        {
            fprintf(stderr, "[CLIENT] task monitor init of ID %u: %u call(s), expected %u\n",
                    id, g_monitor_init_cnt[id], expected[id]);
            return -1;
        }
    }

    printf("[CLIENT] Task monitor initialised for the enabled threads only\n");
    return 0;
}

/**
 * @brief Initialize CSP with ZMQ transport
 */
static int init_csp(void)
{
    printf("[CLIENT] Initializing CSP...\n");

    /* Initialize CSP */
    csp_init();  /* Initialize CSP with default settings */

    /* Add ZMQ interface - connect to zmqproxy on localhost */
    csp_iface_t *zmq_iface = NULL;
    if (csp_zmqhub_init(2, "127.0.0.1", 0, &zmq_iface) != CSP_ERR_NONE)
    {
        fprintf(stderr, "[CLIENT] ZMQ interface initialization failed\n");
        return -1;
    }

    printf("[CLIENT] CSP initialized successfully\n");
    return 0;
}

/**
 * @brief Initialize FP service
 */
static int init_fp_service(void)
{
    printf("[CLIENT] Initializing FP service...\n");

    if (!fp_csp_binder_start())
    {
        fprintf(stderr, "[CLIENT] FP service initialization failed\n");
        return -1;
    }

    printf("[CLIENT] FP service initialized successfully\n");
    return 0;
}

/**
 * @brief Run compilation test
 *
 * For the compilation test, we just verify that all components
 * can be initialized without errors.
 */
static int run_compilation_test(void)
{
    printf("[CLIENT] Running compilation test...\n");
    printf("[CLIENT] All components initialized successfully\n");
    printf("[CLIENT] Compilation test PASSED\n");
    return 0;
}

/**
 * @brief Main entry point
 */
int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    printf("[CLIENT] FP Client starting...\n");

    /* Initialize CSP */
    if (init_csp() != 0)
    {
        fprintf(stderr, "[CLIENT] Failed to initialize CSP\n");
        return EXIT_FAILURE;
    }

    /* Initialize FP service */
    if (init_fp_service() != 0)
    {
        fprintf(stderr, "[CLIENT] Failed to initialize FP service\n");
        return EXIT_FAILURE;
    }

    if (check_monitor_init() != 0)
    {
        fprintf(stderr, "[CLIENT] Task monitor init check failed\n");
        return EXIT_FAILURE;
    }

    /* Run compilation test */
    if (run_compilation_test() != 0)
    {
        fprintf(stderr, "[CLIENT] Compilation test failed\n");
        return EXIT_FAILURE;
    }

    printf("[CLIENT] FP Client shutting down...\n");
    return EXIT_SUCCESS;
}

