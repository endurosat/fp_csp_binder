/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file fake_csp_env.c
 * @brief Stubs for the libcsp parts that the close-race test does not use: interface list, routing table,
 *        de-duplication, promiscuous mode, HMAC and RDP. The test uses the real csp_conn.c,
 *        csp_route.c, csp_io.c, csp_port.c, csp_qfifo.c, csp_buffer.c, csp_crc32.c and csp_id.c.
 */

#include <stdbool.h>
#include <stddef.h>

#include <csp/csp.h>
#include <csp/csp_debug.h>
#include <csp/csp_iflist.h>
#include <csp/csp_rtable.h>
#include <csp/crypto/csp_hmac.h>
#include <csp/interfaces/csp_if_lo.h>

#include "csp_conn.h"
#include "csp_dedup.h"
#include "csp_promisc.h"
#include "csp_rdp.h"
#include "csp_rdp_queue.h"

#include "fake_csp_env.h"

csp_conf_t csp_conf = { .version = 2, .hostname = "server", .model = "test", .revision = "1", .conn_dfl_so = 0, .dedup = CSP_DEDUP_OFF };

uint8_t csp_dbg_buffer_out;
uint8_t csp_dbg_conn_out;
uint8_t csp_dbg_conn_ovf;
uint8_t csp_dbg_conn_reopen;
uint8_t csp_dbg_conn_noroute;
uint8_t csp_dbg_inval_reply;
uint8_t csp_dbg_errno;
uint8_t csp_dbg_rdp_print;
uint8_t csp_dbg_packet_print;

csp_iface_t csp_if_lo = { .name = "LOOP" };

/** @brief The CAN interface of the server node on which the test requests arrive. */
csp_iface_t fake_can_iface = { .name = "CAN", .addr = FAKE_SERVER_ADDR, .netmask = 8 };

csp_iface_t *csp_iflist_get_by_addr(uint16_t addr)
{
    return (addr == FAKE_SERVER_ADDR) ? &fake_can_iface : NULL;
}

csp_iface_t *csp_iflist_get_by_subnet(uint16_t addr, csp_iface_t *from)
{
    (void)addr;
    (void)from;
    return NULL;
}

csp_iface_t *csp_iflist_get_by_isdfl(csp_iface_t *ifc)
{
    (void)ifc;
    return NULL;
}

int csp_iflist_is_within_subnet(uint16_t addr, csp_iface_t *ifc)
{
    (void)addr;
    (void)ifc;
    return 0;
}

csp_route_t *csp_rtable_search_backward(csp_route_t *start_route)
{
    (void)start_route;
    return NULL;
}

csp_route_t *csp_rtable_find_route(uint16_t dest_address)
{
    (void)dest_address;
    return NULL;
}

bool csp_dedup_is_duplicate(csp_packet_t *packet)
{
    (void)packet;
    return false;
}

void csp_promisc_add(csp_packet_t *packet)
{
    (void)packet;
}

int csp_hmac_append(csp_packet_t *packet, bool include_header)
{
    (void)packet;
    (void)include_header;
    return CSP_ERR_NONE;
}

int csp_hmac_verify(csp_packet_t *packet, bool include_header)
{
    (void)packet;
    (void)include_header;
    return CSP_ERR_NONE;
}

void csp_panic(const char *msg)
{
    (void)msg;
}

/* RDP is compiled in, as in a typical target build, but the test uses only UDP connections. */
bool csp_rdp_new_packet(csp_conn_t *conn, csp_packet_t *packet)
{
    (void)conn;
    csp_buffer_free(packet);
    return false;
}

void csp_rdp_init(csp_conn_t *conn)
{
    (void)conn;
}

void csp_rdp_check_timeouts(csp_conn_t *conn)
{
    (void)conn;
}

int csp_rdp_connect(csp_conn_t *conn)
{
    (void)conn;
    return CSP_ERR_NOTSUP;
}

int csp_rdp_close(csp_conn_t *conn, uint8_t closed_by)
{
    (void)conn;
    (void)closed_by;
    return CSP_ERR_NONE;
}

int csp_rdp_send(csp_conn_t *conn, csp_packet_t *packet)
{
    (void)conn;
    (void)packet;
    return CSP_ERR_NOTSUP;
}

int csp_rdp_check_ack(csp_conn_t *conn)
{
    (void)conn;
    return CSP_ERR_NONE;
}

bool csp_rdp_conn_is_active(csp_conn_t *conn)
{
    (void)conn;
    return false;
}

void csp_rdp_queue_flush(csp_conn_t *conn)
{
    (void)conn;
}
