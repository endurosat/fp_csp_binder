/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file close_race_scenario.c  @brief Close-race scenario runner. See close_race_scenario.h. */

#include "close_race_scenario.h"

#include <stdio.h>
#include <string.h>

#include <csp/csp.h>
#include <csp/csp_crc32.h>

#include "csp_conn.h"
#include "csp_qfifo.h"
#include "fake_csp_env.h"
#include "fake_fp.h"
#include "fake_kernel.h"
#include "fp_csp_binder_port.h"

#define CLOSE_RACE_REQ_LEN (9U) /* length of a short FP request */

uint32_t close_race_idle_close_ms = 50U; /* CSP_FP_UDP_IDLE_CLOSE_MS of the test configuration */

static void router_task(void *arg)
{
    (void)arg;

    for (;;)
    {
        (void)csp_route_work();
    }
}

/* Kernel event: the CAN interface delivers one request of the client to the router FIFO. */
static void inject_request(void *arg)
{
    csp_packet_t *p_pkt = csp_buffer_get(0);

    p_pkt->id.pri   = CSP_PRIO_NORM;
    p_pkt->id.flags = CSP_FCRC32;
    p_pkt->id.src   = FAKE_CLIENT_ADDR;
    p_pkt->id.dst   = FAKE_SERVER_ADDR;
    p_pkt->id.dport = CSP_FP_UDP_SERVER_PORT;
    p_pkt->id.sport = FAKE_CLIENT_PORT;
    memset(p_pkt->data, 0, CLOSE_RACE_REQ_LEN);
    p_pkt->data[0] = (uint8_t)(uintptr_t)arg;
    p_pkt->length  = CLOSE_RACE_REQ_LEN;
    (void)csp_crc32_append(p_pkt);

    csp_qfifo_write(p_pkt, &fake_can_iface, NULL);
}

static void reset_csp(void)
{
    /* Unbind port 12 of the last run. The fake kernel removed all queues already. */
    udp_server_cfg.server_socket.rx_queue = NULL;
    (void)csp_socket_close(&udp_server_cfg.server_socket);

    memset(&udp_server_cfg.server_socket, 0, sizeof(udp_server_cfg.server_socket));
    memset(&udp_server_cfg.csp_params, 0, sizeof(udp_server_cfg.csp_params));
    udp_server_cfg.thread_started = false;

    csp_buffer_init();
    csp_conn_init();
    csp_qfifo_init();

    size_t            n_conn = 0U;
    const csp_conn_t *p_conn = csp_conn_get_array(&n_conn);

    for (size_t i = 0U; i < n_conn; i++)
    {
        char name[16];
        (void)snprintf(name, sizeof(name), "conn%u.rxq", (unsigned)i);
        fk_queue_name(p_conn[i].rx_queue, name);
    }
}

void close_race_run(uint32_t idle_ms, uint32_t t_req2_ms, close_race_order_t order, unsigned preempt_at,
                    close_race_result_t *p_res)
{
    close_race_idle_close_ms = idle_ms;

    fk_reset();
    fake_fp_reset();
    reset_csp();

    fk_task_create(FK_ROUTER, router_task, NULL);
    (void)fp_csp_binder_start();
    fk_queue_name(udp_server_cfg.server_socket.rx_queue, "socket12.q");

    if (CLOSE_RACE_T_HANDLER_MS(idle_ms) > 0U)
    {
        fake_fp_set_busy_until(1, CLOSE_RACE_T_REQ1_MS + CLOSE_RACE_T_HANDLER_MS(idle_ms));
    }

    fk_at(CLOSE_RACE_T_REQ1_MS, inject_request, (void *)1);
    fk_at(t_req2_ms, inject_request, (void *)2);

    const fk_task_t first = (order == CLOSE_RACE_ROUTER_FIRST) ? FK_ROUTER : FK_SERVER;
    fk_first_at(t_req2_ms, first);
    fk_preempt(first, t_req2_ms, preempt_at);

    fk_run_until(t_req2_ms + 500U);

    memset(p_res, 0, sizeof(*p_res));
    p_res->n_served = fake_fp_count();

    for (int i = 0; (i < p_res->n_served) && (i < 8); i++)
    {
        p_res->served[i] = fake_fp_request_id(i);
    }

    p_res->buffers_in_use = CSP_BUFFER_COUNT - csp_buffer_remaining();

    size_t            n_conn = 0U;
    const csp_conn_t *p_conn = csp_conn_get_array(&n_conn);

    for (size_t i = 0U; i < n_conn; i++)
    {
        if (p_conn[i].state == CONN_OPEN)
        {
            p_res->open_conns++;
        }
    }

    p_res->preempted = fk_preempt_fired();

    char tag[24];
    (void)snprintf(tag, sizeof(tag), "t=%u ", (unsigned)t_req2_ms);
    const char *p_from = strstr(fk_trace(), tag);
    p_res->p_trace     = (p_from != NULL) ? p_from : fk_trace();
}
