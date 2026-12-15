/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

#include "fp_csp_binder.h"
#include "fp_csp_binder_port.h"
#include "csp_service_cfg.h"
#include "csp/arch/csp_time.h"
#include "csp/csp_id.h"
#include "fp_config_user.h"
#include "fp_disp.h"

#if !defined(ENABLE_UDP_THREAD) && !defined(ENABLE_RDP_THREAD)
#error You must define at least one of the thread options: ENABLE_UDP_THREAD or ENABLE_RDP_THREAD.
#endif

#if defined(ENABLE_UDP_THREAD) && defined(CSP_FP_UDP_CONN_LESS) && \
    (!defined(FP_CSP_BINDER_OS_LOCK) || !defined(FP_CSP_BINDER_OS_UNLOCK))
#error CSP_FP_UDP_CONN_LESS needs FP_CSP_BINDER_OS_LOCK() and FP_CSP_BINDER_OS_UNLOCK() in fp_csp_binder_os.h (see the OS port templates).
#endif

/* Optional per-translation-unit logger init — provided by fp_csp_binder_os.h or defaults to no-op */
FP_CSP_BINDER_INIT_LOGGER

/*
 ***************************************************************************************************
 * INTERNAL DEFINES
 ***************************************************************************************************
 */

/** @brief Maximum time (ms) passed to the pre-request hook to wait for subsystem readiness.
 *
 *  This is the upper bound for how long fp_csp_binder_req_sync() and fp_csp_binder_req_async()
 *  will block waiting for the underlying communication subsystem to come online before issuing
 *  a request. The hook itself (@ref FP_CSP_BINDER_PRE_REQUEST_HOOK) decides how to use this value.
 */
#define MAX_SENSE_WAIT_TIMEOUT_MS (10000U)

/** @brief Time (ms) that a server thread waits for a connection or a request before it reports to the task
 *  monitor again. Bounds the interval of TASK_MONITOR_ALIVE_INDICATION() of an idle server thread. */
#define SERVER_WAIT_MS (30000U)

/*
 ***************************************************************************************************
 * INTERNAL (STATIC) ROUTINES DECLARATION
 ***************************************************************************************************
 */

/** @brief Spawn a CSP server task with the specified parameters
 *  @param[in] p_server_cfg configuration for the server
 *
 *  @retval true: the server is up and running
 *  @retval false: the server setup failed
 */
static bool csp_start_fp_server(csp_server_cfg_t *const p_server_cfg);

/** @brief Refer to fp_disp_session_mgr.h::p_user_alloc_buffer_func_t type for details */
static void *fp_csp_binder_buff_alloc(uint32_t buf_size, uint8_t **pp_data);

/** @brief Dispatch an FP-received packet over CSP
 *
 *  @param[in] p_pkt pointer to the CSP packet containing the FP frame
 *  @param[in] p_csp_binder_params CSP connection parameters for the received packet
 *
 *  @retval true  fp_disp_execute matched a FIDL handler (packet was dispatched)
 *  @retval false fp_disp_execute found no matching handler (frame ignored)
 */
static bool csp_fp_dispatch_rcvd_packet(csp_packet_t *p_pkt, fp_csp_binder_params_t *p_csp_binder_params);

/** @brief This function will be called by the FP service whenever there is a need for FP frame transmission */
static bool fp_csp_binder_send(void *p_disp_ctx);

/** @brief Close the connection of a client request that fp refused without running its session close
 *
 *  Called with the status of the fp request function, while the caller's params are still the binder's. On an
 *  error status, fp_csp_binder_session_close_handler has closed the connection if fp ran the session close
 *  before the request returned. A connection still set belongs to a session whose close fp could not run then:
 *  fp after 1.5.1 retries that close later without the caller's params, and fp up to 1.5.1 drops it, so
 *  nothing else closes the connection.
 *
 *  @param[in,out] p_csp_params communication parameters of the request
 *  @param[in] req_status status of the fp request function
 */
static void fp_csp_binder_close_refused_conn(fp_csp_binder_params_t *const p_csp_params, const fp_cmd_status_t req_status);

/** @brief Log the FP ids of a request that a server thread received */
static void csp_fp_trace_rx(const csp_server_cfg_t *p_server_cfg, const csp_packet_t *p_pkt);

#if defined(ENABLE_UDP_THREAD) && defined(CSP_FP_UDP_CONN_LESS)
/** @brief Serve FP requests on a connectionless socket; does not return
 *  @param[in] p_server_cfg configuration of the server thread
 */
static void csp_fp_serve_conn_less(csp_server_cfg_t *const p_server_cfg);

/** @brief Send the reply to the request that the connectionless UDP server dispatches
 *  @param[in] p_packet reply; the function takes ownership
 *
 *  @retval true  the reply was given to the router
 *  @retval false no request is in dispatch (a reply sent between two requests); the reply is dropped
 */
static bool csp_fp_send_conn_less_reply(csp_packet_t *p_packet);
#endif

/*
 ***************************************************************************************************
 * INTERNAL (STATIC) VARIABLES DEFINITION/DECLARATION
 ***************************************************************************************************
 */

/** @brief CSP system context functions required by FP generated code */
static const fp_csp_binder_sys_cfg_t csp_sys_cfg = {
    .p_send      = &fp_csp_binder_send,
    .p_buf_alloc = &fp_csp_binder_buff_alloc
};

/*
 ***************************************************************************************************
 * EXTERNAL (NON STATIC) ROUTINES DEFINITION
 ***************************************************************************************************
 */

bool fp_csp_binder_start(void)
{
    bool server_thread_res = false;

    // Initialise the task monitor only for the threads that start: a monitor that watches a task from
    // its initialisation would reset the system over a thread that never runs
#ifdef ENABLE_UDP_THREAD
    TASK_MONITOR_INIT(TASK_ID_UDP);
#endif
#ifdef ENABLE_RDP_THREAD
    TASK_MONITOR_INIT(TASK_ID_RDP);
#endif

    // The idle wait comes from the project configuration, not from the server instances of the OS port file:
    // a port file copied from an earlier template does not set it.
#ifdef ENABLE_UDP_THREAD
    udp_server_cfg.idle_close_ms = CSP_FP_UDP_IDLE_CLOSE_MS;
    server_thread_res            = csp_start_fp_server(&udp_server_cfg);
#else
    server_thread_res = true;
#endif

#ifdef ENABLE_RDP_THREAD
    rdp_server_cfg.idle_close_ms = CSP_FP_RDP_IDLE_CLOSE_MS;
    server_thread_res            = server_thread_res && csp_start_fp_server(&rdp_server_cfg) && server_thread_res;
#endif

    return server_thread_res;
}

/*
 ***************************************************************************************************
 * INTERNAL (STATIC) ROUTINES DEFINITION
 ***************************************************************************************************
 */

static void *fp_csp_binder_buff_alloc(uint32_t buf_size, uint8_t **pp_data)
{
    csp_packet_t *p_csp_packet = csp_buffer_get((size_t)buf_size);

    CRIT_ASSERT(NULL != pp_data);

    if (NULL == p_csp_packet)
    {
        *pp_data = NULL;        
    }
    else
    {
        *pp_data = p_csp_packet->data;

        CRIT_ASSERT(buf_size <= UINT16_MAX);
        p_csp_packet->length = (uint16_t)buf_size;
    }

    return (void *)p_csp_packet;
}

static bool csp_start_fp_server(csp_server_cfg_t *const p_server_cfg)
{
    BREAK_ASSERT(NULL != p_server_cfg);

    p_server_cfg->server_socket.opts = p_server_cfg->opts;

#if defined(ENABLE_UDP_THREAD) && defined(CSP_FP_UDP_CONN_LESS)
    // Set here, not in the server instance of the OS port file, so that the port file does not change.
    if (&udp_server_cfg == p_server_cfg)
    {
        p_server_cfg->server_socket.opts |= CSP_SO_CONN_LESS;
    }
#endif

    int32_t csp_res = csp_bind(&p_server_cfg->server_socket,
                               p_server_cfg->listen_port);

    if (CSP_ERR_NONE != csp_res)
    {
        return false;
    }

    csp_res = csp_listen(&p_server_cfg->server_socket,
                         p_server_cfg->backlog_cnt);

    if (CSP_ERR_NONE != csp_res)
    {
        return false;
    }

    /* Delegate OS-specific thread creation to the port */
    return fp_csp_binder_os_start_thread(p_server_cfg);
}

static bool csp_fp_dispatch_rcvd_packet(csp_packet_t *p_pkt, fp_csp_binder_params_t *p_csp_binder_params)
{
    fp_dispatch_info_t disp_ctx = { 0 };

    disp_ctx.data_size = p_pkt->length;
    disp_ctx.p_data    = p_pkt->data;
    // store the active connection handle so that responses can be sent back directly through the same connection
    disp_ctx.p_comm_params = (void *)p_csp_binder_params;

    bool disp_res = fp_disp_execute(
        FP_CFG_CSP_CTX((fp_dispatch_info_t *)&disp_ctx));

    if (!disp_res)
    {
        fp_proto_func_attr_t fp_attr = { 0 };

        if (p_pkt->length >= sizeof(fp_msg_hdr_t))
        {
            fp_proto_get_func_attributes((const fp_msg_hdr_t *)p_pkt->data, &fp_attr);
        }

        // A broadcast goes to every node: one this node has no handler for is not a failure (fp_disp traces it)
        if (FP_FRAME_TYPE_BROADCAST != fp_attr.frame_type)
        {
            ES_TRACE_ERROR("dispatch failed with status 0x%02x", ((fp_msg_hdr_t *)disp_ctx.p_data)->status);
        }
    }

    csp_buffer_free(p_pkt);

    return disp_res;
}

/* === FP request/response cmd_id tracing =====================================================
 * Extract the FP iface/func/cmd_id from a packet payload via the packed fp_msg_hdr_t overlay
 * (cmd_id is the per-transaction tag the client sets and the server echoes in its response).
 * RX lines cover frames received on the server sockets. TX lines cover every frame sent on a
 * connection: this node's responses and its own requests. Responses to this node's requests
 * are read on the client paths and are not logged as RX.
 * For a request this node serves, a lost transaction can be localised:
 * RX-logged + TX-logged => loss is downstream in the CSP transmit path; RX-logged only => no
 * response produced; neither => the request never arrived. */
static void fp_diag_ids(const csp_packet_t *p_pkt, uint16_t *p_iface, uint32_t *p_func, uint16_t *p_cmd)
{
    if ((NULL != p_pkt) && (p_pkt->length >= sizeof(fp_msg_hdr_t)))
    {
        const fp_msg_hdr_t *p_hdr = (const fp_msg_hdr_t *)p_pkt->data;
        *p_iface = p_hdr->iface_id;
        *p_func  = p_hdr->func_id;
        *p_cmd   = p_hdr->cmd_id;
    }
    else
    {
        *p_iface = 0xFFFFU;
        *p_func  = 0xFFFFFFFFU;
        *p_cmd   = 0xFFFFU;
    }
}

/* Frame kind from the packet's own FP header, so a log line says what was sent or received:
 * the same send path carries this node's requests (client) and its responses (server). */
static const char *fp_diag_kind(const csp_packet_t *p_pkt)
{
    const char *p_kind = "?";

    if ((NULL != p_pkt) && (p_pkt->length >= sizeof(fp_msg_hdr_t)))
    {
        fp_proto_func_attr_t attr;
        fp_proto_get_func_attributes((const fp_msg_hdr_t *)p_pkt->data, &attr);

        if (FP_FRAME_TYPE_RESP == attr.frame_type)
        {
            p_kind = "resp";
        }
        else if (FP_FRAME_TYPE_BROADCAST == attr.frame_type)
        {
            p_kind = "bcast";
        }
        else if (attr.frame_type < FP_FRAME_TYPE_RESP)
        {
            p_kind = "req";
        }
        else
        {
            /* invalid frame type: keep "?" */
        }
    }

    return p_kind;
}

void fp_csp_binder_rx_thread_func(void *p_args)
{
    csp_packet_t           *p_rpacket    = NULL;
    csp_server_cfg_t *const p_server_cfg = (csp_server_cfg_t *)p_args;

    CRIT_ASSERT(NULL != p_server_cfg);

#if defined(ENABLE_UDP_THREAD) && defined(CSP_FP_UDP_CONN_LESS)
    if (0U != (p_server_cfg->server_socket.opts & CSP_SO_CONN_LESS))
    {
        csp_fp_serve_conn_less(p_server_cfg);
    }
#endif

    while (true)
    {
        // Report to task monitor that this thread is alive
        TASK_MONITOR_ALIVE_INDICATION(p_server_cfg->task_mon_id);

        p_server_cfg->csp_params.p_active_conn = csp_accept(&p_server_cfg->server_socket,
                                                            SERVER_WAIT_MS);

        if (NULL != p_server_cfg->csp_params.p_active_conn)
        {
            // Serve the connection until it is idle for idle_close_ms, then close it, but only if no request waits.
            // The client can send its next request on the same connection just after the last read timed
            // out; csp_close() would discard that request. csp_close_if_idle() keeps the connection open
            // while a request waits (it is read in the next pass), and a request that comes after the
            // close goes to a new connection.
            do
            {
                while (NULL != (p_rpacket = csp_read(p_server_cfg->csp_params.p_active_conn, p_server_cfg->idle_close_ms)))
                {
                    csp_fp_trace_rx(p_server_cfg, p_rpacket);

                    csp_fp_dispatch_rcvd_packet(p_rpacket, &p_server_cfg->csp_params);

                    // This loop does not end while a packet arrives on the connection within each read timeout. Without
                    // this indication a peer that sends continuously stops the alive reports of a thread that works,
                    // and the task monitor then resets the system
                    TASK_MONITOR_ALIVE_INDICATION(p_server_cfg->task_mon_id);
                }
            } while (CSP_ERR_AGAIN == csp_close_if_idle(p_server_cfg->csp_params.p_active_conn));
        }
    }
}

static void csp_fp_trace_rx(const csp_server_cfg_t *p_server_cfg, const csp_packet_t *p_pkt)
{
    /* Log the FP cmd_id so a request can be matched RX->TX across the trace. */
    uint16_t rx_if;
    uint32_t rx_fn;
    uint16_t rx_cmd;
    fp_diag_ids(p_pkt, &rx_if, &rx_fn, &rx_cmd);
    ES_TRACE_INFO("[%s] RX %s len=%u iface=%u func=0x%08lx cmd_id=%u",
                  p_server_cfg->p_cfg_name, fp_diag_kind(p_pkt), p_pkt->length,
                  (unsigned)rx_if, (unsigned long)rx_fn, (unsigned)rx_cmd);
}

#if defined(ENABLE_UDP_THREAD) && defined(CSP_FP_UDP_CONN_LESS)
static void csp_fp_serve_conn_less(csp_server_cfg_t *const p_server_cfg)
{
    // Each request is read from the socket queue and answered on its own: no connection is opened, held for
    // an idle time or closed, so a request never waits for the idle time of another.
    while (true)
    {
        TASK_MONITOR_ALIVE_INDICATION(p_server_cfg->task_mon_id);

        csp_packet_t *p_rpacket = csp_recvfrom(&p_server_cfg->server_socket, SERVER_WAIT_MS);

        if (NULL == p_rpacket)
        {
            continue;
        }

        csp_fp_trace_rx(p_server_cfg, p_rpacket);

        // The router gives a connectionless socket every packet for its port, RDP ones included, with the RDP
        // header still in the data: there is no RDP connection to serve it, so it is not an FP request.
        if (0U != (p_rpacket->id.flags & CSP_FRDP))
        {
            ES_TRACE_ERROR("[%s] RDP packet from %u:%u on the connectionless UDP server: dropped",
                           p_server_cfg->p_cfg_name, (unsigned)p_rpacket->id.src, (unsigned)p_rpacket->id.sport);
            csp_buffer_free(p_rpacket);
            continue;
        }

        // Keep the header of the request in dispatch: the dispatch frees the request when the handler returns.
        // A reply sent while the request is in dispatch, from any task, goes to its sender. A reply sent after the
        // handler returned goes to the sender of the request in dispatch at that time, or is dropped when there is
        // none. The lock keeps a reply from reading a header that is half written.
        FP_CSP_BINDER_OS_LOCK();
        p_server_cfg->conn_less_req_id   = p_rpacket->id;
        p_server_cfg->conn_less_req_open = true;
        FP_CSP_BINDER_OS_UNLOCK();

        csp_fp_dispatch_rcvd_packet(p_rpacket, &p_server_cfg->csp_params);

        FP_CSP_BINDER_OS_LOCK();
        p_server_cfg->conn_less_req_open = false;
        FP_CSP_BINDER_OS_UNLOCK();
    }
}

static bool csp_fp_send_conn_less_reply(csp_packet_t *p_packet)
{
    // Copy the flag and the header in one step: the server thread writes them when the next request comes.
    FP_CSP_BINDER_OS_LOCK();
    const bool     req_open = udp_server_cfg.conn_less_req_open;
    const csp_id_t req      = udp_server_cfg.conn_less_req_id;
    FP_CSP_BINDER_OS_UNLOCK();

    const csp_id_t *const p_req = &req;

    if (!req_open)
    {
        ES_TRACE_ERROR("[%s] reply with no request in dispatch: dropped", udp_server_cfg.p_cfg_name);
        csp_buffer_free(p_packet);

        return false;
    }

    uint16_t tx_if;
    uint32_t tx_fn;
    uint16_t tx_cmd;
    uint16_t tx_len = p_packet->length;
    const char *const p_tx_kind = fp_diag_kind(p_packet);
    fp_diag_ids(p_packet, &tx_if, &tx_fn, &tx_cmd);

    // The header that a connection gives the reply (csp-es, csp_route.c): the request's priority and flags, the
    // request's destination as source, and the two ports swapped, so the reply comes from the server port. Clients
    // match a reply on that port. One difference: a request to the broadcast address is answered from the address
    // of the outgoing interface, as csp_sendto_reply() does, while a connection would answer from the broadcast
    // address.
    p_packet->id.flags = p_req->flags;
    p_packet->id.src   = (p_req->dst != csp_id_get_max_nodeid()) ? p_req->dst : 0U;

    csp_sendto(p_req->pri, p_req->src, p_req->sport, p_req->dport, CSP_O_SAME, p_packet);

    ES_TRACE_INFO("TX %s len=%u iface=%u func=0x%08lx cmd_id=%u -> %u:%u",
                  p_tx_kind, (unsigned)tx_len, (unsigned)tx_if, (unsigned long)tx_fn, (unsigned)tx_cmd,
                  (unsigned)p_req->src, (unsigned)p_req->sport);

    return true;
}
#endif

static bool fp_csp_binder_send(void *p_disp_ctx)
{
    fp_dispatch_info_t     *p_ctx             = (fp_dispatch_info_t *)p_disp_ctx;
    fp_csp_binder_params_t *p_csp_params      = (fp_csp_binder_params_t *)p_ctx->p_comm_params;
    csp_packet_t           *p_client_resp_pkt = NULL;

    // try to obtain a reference to the external buffer which was already allocated (if any)
    csp_packet_t *p_packet = (csp_packet_t *)p_ctx->p_ext_buf_ref;

    if (NULL == p_packet)
    {
        // send function called with a buffer onto the stack, hence we need to copy it to a new CSP-allocated buffer
        p_packet = csp_buffer_get((size_t)p_ctx->data_size);

        if (NULL == p_packet)
        {
            ES_TRACE_ERROR("could not allocate packet of size %zu", (size_t)(p_ctx->data_size));
            return false;
        }

        BREAK_ASSERT(p_ctx->data_size <= UINT16_MAX);
        p_packet->length = (uint16_t)p_ctx->data_size;

        (void)memcpy(p_packet->data, p_ctx->p_data, (size_t)p_packet->length);
    }

#if defined(ENABLE_UDP_THREAD) && defined(CSP_FP_UDP_CONN_LESS)
    // Reply of the connectionless UDP server: recognised by its own parameters, which the server thread owns, and
    // not by a field that a caller of the client functions could leave unset.
    if (&udp_server_cfg.csp_params == p_csp_params)
    {
        return csp_fp_send_conn_less_reply(p_packet);
    }
#endif

    // Broadcast path: no connection was established (broadcasts are connectionless)
    if (NULL == p_csp_params->p_active_conn)
    {
        ES_TRACE_DEBUG(">>> bcast sending %d byte(s) to node %u:%u",
                       p_packet->length, p_csp_params->dest, p_csp_params->dport);

        csp_sendto(p_csp_params->prio,
                   p_csp_params->dest,
                   p_csp_params->dport,
                   CSP_ANY,
                   p_csp_params->opts,
                   p_packet);

        return true;
    }

    ES_TRACE_DEBUG(">>> sending %d byte(s) to node addr '%u:%u'", p_packet->length, csp_conn_dst(p_csp_params->p_active_conn), csp_conn_dport(p_csp_params->p_active_conn));

    /* Capture FP ids BEFORE csp_send() consumes/frees p_packet, log AFTER. */
    uint16_t tx_if;
    uint32_t tx_fn;
    uint16_t tx_cmd;
    uint16_t tx_len = p_packet->length;
    const char *const p_tx_kind = fp_diag_kind(p_packet);
    fp_diag_ids(p_packet, &tx_if, &tx_fn, &tx_cmd);

    csp_send(p_csp_params->p_active_conn, p_packet);

    ES_TRACE_INFO("TX %s len=%u iface=%u func=0x%08lx cmd_id=%u -> %u:%u",
                  p_tx_kind, (unsigned)tx_len, (unsigned)tx_if, (unsigned long)tx_fn, (unsigned)tx_cmd,
                  (unsigned)csp_conn_dst(p_csp_params->p_active_conn),
                  (unsigned)csp_conn_dport(p_csp_params->p_active_conn));

    fp_disp_client_session_t const *p_cli_session = (fp_disp_client_session_t *)(((NULL != p_ctx->p_assigned_sess) &&
                                                                                  ((const fp_disp_session_attributes_t *)p_ctx->p_assigned_sess->p_session_attr)->sess_type == FP_DISP_SESSION_TYPE_CLIENT)
                                                                                     ? p_ctx->p_assigned_sess
                                                                                     : NULL);

    bool send_status = true;

    if ((NULL != p_cli_session) && (FP_REQ_TYPE_SYNC == p_cli_session->req_type))
    {
        // Deadline-bounded loop so stray/injected frames don't kill the session.
        // Anti-spoofing: drop packets whose CSP source address doesn't match the expected server.
        bool got_response     = false;
        uint32_t deadline_ms  = csp_get_ms() + p_csp_params->timeout;

        while (true)
        {
            uint32_t now_ms       = csp_get_ms();
            /* Wrapping unsigned subtraction: correct even when deadline_ms wrapped past
             * UINT32_MAX. If the difference exceeds the original timeout the deadline has
             * already passed (clock advanced past wrap point), so treat as expired. */
            uint32_t remaining_ms = deadline_ms - now_ms;
            if (remaining_ms == 0U || remaining_ms > p_csp_params->timeout) { break; }

            p_client_resp_pkt = csp_read(p_csp_params->p_active_conn, remaining_ms);

            if (NULL == p_client_resp_pkt)
            {
                // csp_read timed out — no more packets will arrive within deadline
                break;
            }

            ES_TRACE_DEBUG("<S< rcvd %d byte(s) from node addr '%u:%u'",
                           p_client_resp_pkt->length,
                           (unsigned)p_client_resp_pkt->id.src,
                           csp_conn_sport(p_csp_params->p_active_conn));

            // Anti-spoofing: reject packets whose source node doesn't match the configured server
            if ((int)p_csp_params->dest != (int)p_client_resp_pkt->id.src)
            {
                ES_TRACE_WARN("<S< src mismatch: expected=%u got=%u — dropping frame",
                              (unsigned)p_csp_params->dest,
                              (unsigned)p_client_resp_pkt->id.src);
                csp_buffer_free(p_client_resp_pkt);
                continue;
            }

            // Dispatch, and stop at the first frame that matches a FIDL
            if (csp_fp_dispatch_rcvd_packet(p_client_resp_pkt, p_csp_params))
            {
                p_client_resp_pkt = NULL; /* ownership transferred; prevent any future UAF */
                got_response = true;
                break;
            }
        }

        if (!got_response)
        {
            // The synchronous read loop timed out (or all received frames were rejected).
            // The response event will never be signalled — report a send failure so the
            // caller gets FP_CMD_STATUS_SENDERR immediately instead of waiting again.
            ES_TRACE_WARN("<S< sync FP response timed out after %lu ms (node %u:%u)",
                          (unsigned long)p_csp_params->timeout, p_csp_params->dest, p_csp_params->dport);

            send_status = false;
        }

        (void)csp_close(p_csp_params->p_active_conn);
        p_csp_params->p_active_conn = NULL;
    }
    else
    {
        // leave the asynchronous session to be tracked in a separate task...
        // the connection will be closed by the session monitoring or when an asynchronous response is received
    }

    return send_status;
}

static void fp_csp_binder_close_refused_conn(fp_csp_binder_params_t *const p_csp_params, const fp_cmd_status_t req_status)
{
    if ((FP_CMD_STATUS_NOERROR == req_status) || (NULL == p_csp_params->p_active_conn))
    {
        return;
    }

    ES_TRACE_WARN("closing the connection of a refused request to node %u:%u (status 0x%02x): fp did not close its session",
                  p_csp_params->dest, p_csp_params->dport, (unsigned)req_status);

    (void)csp_close(p_csp_params->p_active_conn);
    p_csp_params->p_active_conn = NULL;
}

const fp_csp_binder_sys_cfg_t *fp_csp_binder_get_csp_sys_cfg(void)
{
    return &csp_sys_cfg;
}

fp_cmd_status_t fp_csp_binder_req_sync(const fp_frame_type_t frame_type, fp_csp_binder_params_t *const p_csp_params, p_client_req_sync_t p_req_func, fp_dispatch_info_t *p_disp_ctx, void *p_request_data, void *p_resp, const uint32_t timeout)
{
    BREAK_ASSERT(NULL != p_csp_params);
    BREAK_ASSERT(NULL != p_req_func);
    BREAK_ASSERT(NULL != p_disp_ctx);

    if ((NULL == p_csp_params) || (NULL == p_req_func) || (NULL == p_disp_ctx))
    {
        return FP_CMD_STATUS_INVARGS;
    }

    fp_cmd_status_t hook_res = FP_CSP_BINDER_PRE_REQUEST_HOOK(MAX_SENSE_WAIT_TIMEOUT_MS);

    if (FP_CMD_STATUS_NOERROR != hook_res)
    {
        return hook_res;
    }

    // ensure the connection and the pending response are always NULL for client requests
    p_csp_params->p_active_conn = NULL;
    p_csp_params->p_pending_pkt = NULL;

    p_csp_params->timeout = timeout;

    // store CSP-specific connection information for later use by @ref fp_csp_binder_send
    p_disp_ctx->p_comm_params = (void *)p_csp_params;

    fp_cmd_status_t req_status = (*p_req_func)(FP_CFG_CSP_CTX((fp_dispatch_info_t *)p_disp_ctx), frame_type, p_request_data, p_resp, timeout);

    fp_csp_binder_close_refused_conn(p_csp_params, req_status);

    return req_status;
}

fp_cmd_status_t fp_csp_binder_req_async(const fp_frame_type_t frame_type, fp_csp_binder_params_t *const p_csp_params, p_client_req_async_t p_req_func, fp_dispatch_info_t *p_disp_ctx, void *p_request_data, fp_generic_response_handler_t p_resp_handler, const uint32_t timeout)
{
    BREAK_ASSERT(NULL != p_csp_params);
    BREAK_ASSERT(NULL != p_req_func);
    BREAK_ASSERT(NULL != p_disp_ctx);

    if ((NULL == p_csp_params) || (NULL == p_req_func) || (NULL == p_disp_ctx))
    {
        return FP_CMD_STATUS_INVARGS;
    }

    fp_cmd_status_t hook_res = FP_CSP_BINDER_PRE_REQUEST_HOOK(MAX_SENSE_WAIT_TIMEOUT_MS);

    if (FP_CMD_STATUS_NOERROR != hook_res)
    {
        return hook_res;
    }

    // ensure the connection and the pending response are always NULL for client requests
    p_csp_params->p_active_conn = NULL;
    p_csp_params->p_pending_pkt = NULL;

    p_csp_params->timeout = timeout;

    // store CSP-specific connection information for later use by @ref fp_csp_binder_send
    p_disp_ctx->p_comm_params = (void *)p_csp_params;

    fp_cmd_status_t req_status = (*p_req_func)(FP_CFG_CSP_CTX((fp_dispatch_info_t *)p_disp_ctx), frame_type, p_request_data, p_resp_handler, timeout);

    // an accepted request leaves its connection to its session, which closes it
    fp_csp_binder_close_refused_conn(p_csp_params, req_status);

    return req_status;
}

fp_cmd_status_t fp_csp_binder_send_bcast(fp_csp_binder_params_t *const p_csp_params, p_server_bcast_t p_bcast_func, fp_dispatch_info_t *p_disp_ctx, void *p_bcast_data)
{
    BREAK_ASSERT(NULL != p_csp_params);
    BREAK_ASSERT(NULL != p_bcast_func);
    BREAK_ASSERT(NULL != p_disp_ctx);

    if ((NULL == p_csp_params) || (NULL == p_bcast_func) || (NULL == p_disp_ctx))
    {
        return FP_CMD_STATUS_INVARGS;
    }

    // ensure the connection is always NULL for broadcasts
    p_csp_params->p_active_conn = NULL;

    // store CSP-specific connection information for later use by @ref fp_csp_binder_send
    p_disp_ctx->p_comm_params = (void *)p_csp_params;

    return (*p_bcast_func)(FP_CFG_CSP_CTX((fp_dispatch_info_t *)p_disp_ctx), p_bcast_data) ? FP_CMD_STATUS_NOERROR : FP_CMD_STATUS_SENDERR;
}

fp_cmd_status_t fp_csp_get_dispatch_comm_params(fp_dispatch_info_t *p_disp_ctx, fp_csp_binder_params_t **pp_csp_params)
{
    BREAK_ASSERT(NULL != p_disp_ctx);
    BREAK_ASSERT(NULL != pp_csp_params);
    if ((NULL == pp_csp_params) || (NULL == p_disp_ctx))
    {
        return FP_CMD_STATUS_INVARGS;
    }

    *pp_csp_params = (fp_csp_binder_params_t *)p_disp_ctx->p_comm_params;

    return FP_CMD_STATUS_NOERROR;
}
