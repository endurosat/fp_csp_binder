/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_csp.c  @brief Fake CSP API. Only the connection calls of a client request do something: csp_connect()
 *  hands out a connection from a small pool and csp_close() returns it. The server calls are never reached. */
#include "fake_csp.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include <csp/csp.h>
#include <csp/csp_id.h>

#define FAKE_CSP_CONN_CNT (8)

/* csp_conn_t is opaque outside csp-es: the fake hands out the addresses of these slots */
typedef struct
{
    bool open;
} fake_conn_t;

static fake_conn_t conns[FAKE_CSP_CONN_CNT];
static int         double_close_cnt;

void fake_csp_reset(void)
{
    memset(conns, 0, sizeof(conns));
    double_close_cnt = 0;
}

int fake_csp_open_conn_cnt(void)
{
    int cnt = 0;

    for (int i = 0; i < FAKE_CSP_CONN_CNT; i++)
    {
        cnt += conns[i].open ? 1 : 0;
    }

    return cnt;
}

int fake_csp_double_close_cnt(void)
{
    return double_close_cnt;
}

csp_conn_t *csp_connect(uint8_t prio, uint16_t dst, uint8_t dst_port, uint32_t timeout, uint32_t opts)
{
    (void)prio;
    (void)dst;
    (void)dst_port;
    (void)timeout;
    (void)opts;

    for (int i = 0; i < FAKE_CSP_CONN_CNT; i++)
    {
        if (!conns[i].open)
        {
            conns[i].open = true;
            return (csp_conn_t *)&conns[i];
        }
    }

    return NULL;
}

int csp_close(csp_conn_t *conn)
{
    fake_conn_t *p_conn = (fake_conn_t *)conn;

    if ((NULL == p_conn) || !p_conn->open)
    {
        double_close_cnt++;
        return CSP_ERR_NONE;
    }

    p_conn->open = false;

    return CSP_ERR_NONE;
}

int csp_close_if_idle(csp_conn_t *conn)
{
    return csp_close(conn);
}

csp_packet_t *csp_buffer_get(size_t unused)
{
    (void)unused;
    return (csp_packet_t *)calloc(1, sizeof(csp_packet_t));
}

void csp_buffer_free(void *buffer)
{
    free(buffer);
}

void csp_send(csp_conn_t *conn, csp_packet_t *packet)
{
    (void)conn;
    csp_buffer_free(packet);
}

void csp_sendto(uint8_t prio, uint16_t dst, uint8_t dst_port, uint8_t src_port, uint32_t opts, csp_packet_t *packet)
{
    (void)prio;
    (void)dst;
    (void)dst_port;
    (void)src_port;
    (void)opts;
    csp_buffer_free(packet);
}

void csp_sendto_reply(const csp_packet_t *request, csp_packet_t *reply, uint32_t opts)
{
    (void)request;
    (void)opts;
    csp_buffer_free(reply);
}

csp_packet_t *csp_read(csp_conn_t *conn, uint32_t timeout)
{
    (void)conn;
    (void)timeout;
    return NULL;
}

csp_packet_t *csp_recvfrom(csp_socket_t *socket, uint32_t timeout)
{
    (void)socket;
    (void)timeout;
    return NULL;
}

csp_conn_t *csp_accept(csp_socket_t *socket, uint32_t timeout)
{
    (void)socket;
    (void)timeout;
    return NULL;
}

int csp_bind(csp_socket_t *socket, uint8_t port)
{
    (void)socket;
    (void)port;
    return CSP_ERR_NONE;
}

int csp_listen(csp_socket_t *socket, size_t backlog)
{
    (void)socket;
    (void)backlog;
    return CSP_ERR_NONE;
}

int csp_conn_dport(const csp_conn_t *conn)
{
    (void)conn;
    return 0;
}

int csp_conn_sport(const csp_conn_t *conn)
{
    (void)conn;
    return 0;
}

int csp_conn_dst(const csp_conn_t *conn)
{
    (void)conn;
    return 0;
}

int csp_conn_src(const csp_conn_t *conn)
{
    (void)conn;
    return 0;
}

uint32_t csp_get_ms(void)
{
    return 0U;
}

unsigned int csp_id_get_max_nodeid(void)
{
    return 0x3FFFU;
}
