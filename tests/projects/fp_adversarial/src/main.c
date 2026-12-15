/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/*
 * Adversarial test for fp_csp_binder client-path hardening.
 * T1 — F1 (spoofing), sync path   — MUST FAIL before fix
 * T2 — F2 (DoS stray frame), sync — MUST FAIL before fix
 * T3 — F1 (spoofing), async path  — MUST FAIL before fix
 * T4 — sync path closes its connection exactly once
 * T5 — async path: after the callback the binder closes the connection once, then clears
 *      p_active_conn (reply and timeout cases)
 * T6 — server thread reports alive after each packet of a continuous stream on one connection
 * T7 — async path: the response handler and the release handler run without the client-session
 *      lock (another thread can take it meanwhile), and the release handler runs once, after the
 *      connection is closed (reply and timeout cases)
 * T8 — async path: a stray frame from the addressed node with a wrong command ID is dropped and
 *      freed, the request stays open, and the real reply is then delivered once
 * T9 — sync path with params set field by field (p_pending_pkt left stale): the session close
 *      does not free what the stale field points to
 * T10 — a session closed while a response is still parked frees that response once and closes
 *      its connection once
 * T11 — the UDP server's reply has the header a client matches it on (source port = server port,
 *      ports and addresses swapped, the request's priority and CRC32 flag), with a fixed source
 *      port and with a new source port per request; same header with and without connections
 * T12 — connectionless build only: a packet with the RDP flag on the UDP server port is not
 *      dispatched as an FP request; the same request without the flag is answered
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <time.h>

#include "csp/csp.h"
#include "csp/csp_crc32.h"
#include "csp/csp_interface.h"
#include "csp/interfaces/csp_if_lo.h"
#include "fp_csp_binder.h"
#include "fp_csp_binder_cfg.h"
#include "fp_disp.h"
#include "fp_disp_client.h"
#include "fp_disp_session_mgr.h"
#include "fp_registry.h"
#include "fp_proto.h"
#include "fp_config_user.h"

/* -----------------------------------------------------------------------
 * Test constants
 * ----------------------------------------------------------------------- */
/* Node 0 = loopback address (csp_if_lo.addr). All traffic uses the CSP
 * fast-loopback path (csp_io.c:102) so no zmqproxy or external routing is needed. */
#define TEST_SERVER_NODE       (0U)
#define TEST_CLIENT_NODE       (0U)
#define TEST_ATTACKER_NODE     (7U)
#define TEST_SERVER_PORT       (CSP_FP_UDP_SERVER_PORT)
#define SERVER_REPLY_HOLD_MS   (50U)
#define TRACKER_PERIOD_MS      (5U)    /* period of the session tracker thread */
#define REQUEST_TIMEOUT_MS     (2000U)

#define TEST_IFACE_ID          (0x0042U)
#define TEST_FUNC_ID           (0x00000001UL)

#define KNOWN_PAYLOAD_BYTE     (0xABU)
#define KNOWN_PAYLOAD_SIZE     (4U)

/* Ephemeral sport for the first csp_connect slot (CSP_PORT_MAX_BIND + 1 = 17) */
#define CLIENT_CONN_SPORT      (17U)

/* -----------------------------------------------------------------------
 * T3 async test shared state
 * ----------------------------------------------------------------------- */
typedef struct {
    sem_t             done;
    fp_cmd_status_t   status;
    uint8_t           payload[KNOWN_PAYLOAD_SIZE];
} async_result_t;

static async_result_t *g_async_result = NULL; /* set before each T3 run */

static void async_resp_handler(void                 *p_disp_ctx,
                                uint8_t              *p_untyped_resp,
                                const fp_cmd_status_t cmd_status)
{
    (void)p_disp_ctx;
    if (g_async_result == NULL) { return; }
    g_async_result->status = cmd_status;
    if (p_untyped_resp != NULL)
    {
        /* p_untyped_resp points to the full response buffer (fp_msg_hdr_t + payload).
         * Skip the header to get to the payload bytes. */
        memcpy(g_async_result->payload,
               p_untyped_resp + sizeof(fp_msg_hdr_t),
               KNOWN_PAYLOAD_SIZE);
    }
    sem_post(&g_async_result->done);
}

/* -----------------------------------------------------------------------
 * Shared state
 * ----------------------------------------------------------------------- */
static atomic_uint_least16_t g_client_cmd_id       = ATOMIC_VAR_INIT(UINT16_MAX);
static atomic_int            g_server_handler_fired = ATOMIC_VAR_INIT(0);

/* Shared csp_params so attacker can read p_active_conn → sport after open */
static fp_csp_binder_params_t g_client_csp_params;

/* -----------------------------------------------------------------------
 * Connection lifecycle tracking (linked with -Wl,--wrap=csp_connect,
 * --wrap=csp_accept,--wrap=csp_close; see CMakeLists.txt).
 * A connection is recorded as open when csp_connect or csp_accept returns it.
 * A csp_close of a connection that is not open counts as a double close: once
 * libcsp reuses the slot, such a close would end another user's connection.
 * ----------------------------------------------------------------------- */
#define CONN_TRACK_MAX (64U)

static pthread_mutex_t   g_conn_track_lock = PTHREAD_MUTEX_INITIALIZER;
static const csp_conn_t *g_open_conns[CONN_TRACK_MAX];
static atomic_int        g_double_close_cnt = ATOMIC_VAR_INIT(0);
static atomic_int        g_accept_cnt       = ATOMIC_VAR_INIT(0); /* connections accepted by the server threads */

csp_conn_t *__real_csp_connect(uint8_t prio, uint16_t dst, uint8_t dst_port, uint32_t timeout, uint32_t opts);
csp_conn_t *__real_csp_accept(csp_socket_t *socket, uint32_t timeout);
int         __real_csp_close(csp_conn_t *conn);

csp_conn_t *__wrap_csp_connect(uint8_t prio, uint16_t dst, uint8_t dst_port, uint32_t timeout, uint32_t opts);
csp_conn_t *__wrap_csp_accept(csp_socket_t *socket, uint32_t timeout);
int         __wrap_csp_close(csp_conn_t *conn);

static void conn_track_open(const csp_conn_t *conn)
{
    if (NULL == conn) { return; }

    pthread_mutex_lock(&g_conn_track_lock);
    for (uint32_t i = 0; i < CONN_TRACK_MAX; i++)
    {
        if (NULL == g_open_conns[i])
        {
            g_open_conns[i] = conn;
            break;
        }
    }
    pthread_mutex_unlock(&g_conn_track_lock);
}

/* Returns true when conn was open (and marks it closed). */
static bool conn_track_close(const csp_conn_t *conn)
{
    bool was_open = false;

    pthread_mutex_lock(&g_conn_track_lock);
    for (uint32_t i = 0; i < CONN_TRACK_MAX; i++)
    {
        if (conn == g_open_conns[i])
        {
            g_open_conns[i] = NULL;
            was_open        = true;
            break;
        }
    }
    pthread_mutex_unlock(&g_conn_track_lock);

    return was_open;
}

csp_conn_t *__wrap_csp_connect(uint8_t prio, uint16_t dst, uint8_t dst_port, uint32_t timeout, uint32_t opts)
{
    csp_conn_t *conn = __real_csp_connect(prio, dst, dst_port, timeout, opts);
    conn_track_open(conn);
    return conn;
}

csp_conn_t *__wrap_csp_accept(csp_socket_t *socket, uint32_t timeout)
{
    csp_conn_t *conn = __real_csp_accept(socket, timeout);
    conn_track_open(conn);
    if (NULL != conn) { atomic_fetch_add(&g_accept_cnt, 1); }
    return conn;
}

/* T5 ordering probe: the params under test, and whether their connection was closed
 * while p_active_conn still pointed to it (close before clear). */
static fp_csp_binder_params_t *volatile g_t5_params        = NULL;
static atomic_int                       g_t5_closed_while_set = ATOMIC_VAR_INIT(0);

int __wrap_csp_close(csp_conn_t *conn)
{
    fp_csp_binder_params_t *const p_t5 = g_t5_params;
    if ((NULL != p_t5) && (NULL != conn) && (conn == p_t5->p_active_conn))
    {
        atomic_store(&g_t5_closed_while_set, 1);
    }

    /* Untrack before the real close: libcsp cannot hand the slot out again until it is closed. */
    if ((NULL != conn) && !conn_track_close(conn))
    {
        atomic_fetch_add(&g_double_close_cnt, 1);
        printf("[ADV] double close of connection %p\n", (void *)conn);
    }
    return __real_csp_close(conn);
}

/* -----------------------------------------------------------------------
 * FP server dispatch context
 * ----------------------------------------------------------------------- */
static fp_dispatch_info_t g_server_disp_ctx;

/* -----------------------------------------------------------------------
 * FP server request handler — sleeps SERVER_REPLY_HOLD_MS then replies
 * ----------------------------------------------------------------------- */
static void server_handler(fp_dispatch_info_t *p_disp_ctx)
{
    /* Publish cmd_id so attacker can craft a matching spoofed frame (T1).
     * Set g_server_handler_fired AFTER cmd_id so the attacker sees a consistent
     * snapshot: it polls g_server_handler_fired and then reads g_client_cmd_id. */
    const fp_msg_hdr_t *p_req_hdr = (const fp_msg_hdr_t *)p_disp_ctx->p_data;
    atomic_store(&g_client_cmd_id, p_req_hdr->cmd_id);
    atomic_store(&g_server_handler_fired, 1);

    struct timespec hold = { .tv_sec = 0, .tv_nsec = SERVER_REPLY_HOLD_MS * 1000000L };
    nanosleep(&hold, NULL);

    uint8_t reply_buf[sizeof(fp_msg_hdr_t) + KNOWN_PAYLOAD_SIZE];
    fp_msg_hdr_t *p_hdr = (fp_msg_hdr_t *)reply_buf;
    memcpy(p_hdr, p_disp_ctx->p_data, sizeof(fp_msg_hdr_t));
    fp_proto_set_function_type(p_hdr, TEST_FUNC_ID, FP_FRAME_TYPE_RESP);
    p_hdr->status = FP_CMD_STATUS_NOERROR;
    memset(reply_buf + sizeof(fp_msg_hdr_t), KNOWN_PAYLOAD_BYTE, KNOWN_PAYLOAD_SIZE);

    p_disp_ctx->p_data    = reply_buf;
    p_disp_ctx->data_size = (uint32_t)sizeof(reply_buf);

    fp_dispatch_sys_context_t *p_sys_ctx = p_disp_ctx->p_sys_ctx;
    if (p_sys_ctx && p_sys_ctx->p_send)
    {
        p_sys_ctx->p_send(p_disp_ctx);
    }
}

/* -----------------------------------------------------------------------
 * T6: alive indications of the server threads, and a request the server
 * handles at once and does not answer.
 * fp_csp_binder_cfg.h maps TASK_MONITOR_ALIVE_INDICATION to this hook; it
 * replaces the weak no-op in fp_csp_binder_os.c.
 * ----------------------------------------------------------------------- */
#define T6_FUNC_ID             (0x00000002UL)
#define T6_TASK_ID_CNT         (2U)    /* TASK_ID_UDP, TASK_ID_RDP */

static atomic_uint g_alive_cnt[T6_TASK_ID_CNT];
static atomic_uint g_t6_handled_cnt = ATOMIC_VAR_INIT(0);

void fp_csp_binder_test_alive_indication(uint16_t task_id)
{
    if (task_id < T6_TASK_ID_CNT)
    {
        atomic_fetch_add(&g_alive_cnt[task_id], 1);
    }
}

static void t6_stream_handler(fp_dispatch_info_t *p_disp_ctx)
{
    (void)p_disp_ctx;
    atomic_fetch_add(&g_t6_handled_cnt, 1);
}

static const fidl_func_t g_test_func_list[] = {
    { .func_id = TEST_FUNC_ID, .p_on_func_cbk = server_handler },
    { .func_id = T6_FUNC_ID,   .p_on_func_cbk = t6_stream_handler }
};

static const fidl_if_t g_test_server_fidl = {
    .version     = 1,
    .gen_type    = FIDL_TYPE_SERVER,
    .fidl_if_id  = TEST_IFACE_ID,
    .func_count  = 2,
    .p_func_list = g_test_func_list
};

/* -----------------------------------------------------------------------
 * Client FIDL — needed so fp_disp_execute can route server responses back
 * to the waiting session (via fp_disp_client_handle_resp).
 * In generated code the FIDL tool emits this automatically.
 * ----------------------------------------------------------------------- */
#define TEST_RESP_SIZE  (sizeof(fp_msg_hdr_t) + KNOWN_PAYLOAD_SIZE)

static void client_resp_handler(fp_dispatch_info_t *p_disp_ctx)
{
    fp_disp_client_handle_resp(p_disp_ctx, (uint32_t)TEST_RESP_SIZE);
}

static const fidl_func_t g_test_client_func_list[] = {
    { .func_id = TEST_FUNC_ID, .p_on_func_cbk = client_resp_handler }
};

static const fidl_if_t g_test_client_fidl = {
    .version     = 1,
    .gen_type    = FIDL_TYPE_CLIENT,
    .fidl_if_id  = TEST_IFACE_ID,
    .func_count  = 1,
    .p_func_list = g_test_client_func_list
};

/* -----------------------------------------------------------------------
 * FIDL send-request wrapper matching p_client_req_sync_t:
 *   (disp_ctx, frame_type, p_req, p_resp, timeout)
 * Bridges to fp_disp_client_send_req_bounded, which needs explicit iface/func IDs
 * and the size of the response buffer: every synchronous caller passes a
 * TEST_RESP_SIZE buffer, as generated client code passes its typed response.
 * ----------------------------------------------------------------------- */
static fp_cmd_status_t test_send_req(fp_dispatch_info_t *p_disp_ctx,
                                     const fp_frame_type_t frame_type,
                                     void *p_request_data,
                                     void *p_resp,
                                     const uint32_t timeout)
{
    return fp_disp_client_send_req_bounded(p_disp_ctx,
                                           TEST_IFACE_ID,
                                           TEST_FUNC_ID,
                                           frame_type,
                                           (uint8_t *)p_request_data,
                                           (uint32_t)sizeof(fp_msg_hdr_t),
                                           (uint8_t *)p_resp,
                                           (uint32_t)TEST_RESP_SIZE,
                                           NULL,
                                           timeout);
}

static fp_cmd_status_t test_send_req_async(fp_dispatch_info_t            *p_disp_ctx,
                                            const fp_frame_type_t          frame_type,
                                            void                          *p_request_data,
                                            fp_generic_response_handler_t  p_resp_handler,
                                            const uint32_t                 timeout)
{
    return fp_disp_client_send_req_bounded(p_disp_ctx,
                                           TEST_IFACE_ID,
                                           TEST_FUNC_ID,
                                           frame_type,
                                           (uint8_t *)p_request_data,
                                           (uint32_t)sizeof(fp_msg_hdr_t),
                                           NULL, /* async: no sync resp buffer */
                                           0U,
                                           p_resp_handler,
                                           timeout);
}

/* -----------------------------------------------------------------------
 * Attacker thread: injects an adversarial frame into the CSP routing queue
 * using csp_qfifo_write so we can set id.src to any node address.
 *
 * mode 0 = T1: correct (iface_id, func_id, cmd_id), wrong payload, src=ATTACKER
 * mode 1 = T2: wrong cmd_id (0xDEAD), src=ATTACKER
 * mode 2 = T8: wrong cmd_id (0xDEAD), src=SERVER (passes the source check)
 * ----------------------------------------------------------------------- */
typedef struct {
    pthread_barrier_t *p_barrier;
    int                mode;
} attacker_args_t;

static void *attacker_thread(void *arg)
{
    attacker_args_t *a = (attacker_args_t *)arg;

    /* Wait until the client fires the request */
    pthread_barrier_wait(a->p_barrier);

    /* Poll until server_handler fires — this guarantees:
     * (a) g_client_cmd_id is published with the real cmd_id, and
     * (b) the CSP connection is open (p_active_conn set before send).
     * Timeout after 1 second to avoid hanging the test. */
    const int POLL_LIMIT = 1000; /* 1000 × 1ms = 1s */
    int polls = 0;
    while (atomic_load(&g_server_handler_fired) == 0 && polls < POLL_LIMIT)
    {
        usleep(1000); /* 1ms */
        polls++;
    }

    /* Read the actual client ephemeral port (idin.dport = sport_outgoing).
     * csp_conn_dport() returns idin.dport which is the port replies must be
     * addressed to — i.e. the client's own outgoing sport. */
    uint8_t client_sport = CLIENT_CONN_SPORT; /* fallback */
    /* C11 ordering: fp_csp_binder_send sets p_active_conn via csp_connect, then
     * server_handler fires and does atomic_store(&g_server_handler_fired, 1).
     * The atomic_load of g_server_handler_fired above establishes a happens-before
     * edge that covers all writes preceding the store, including p_active_conn.
     * No separate lock needed. */
    if (g_client_csp_params.p_active_conn != NULL)
    {
        client_sport = (uint8_t)csp_conn_dport(g_client_csp_params.p_active_conn);
    }

    /* Build FP payload */
    uint8_t adv_buf[sizeof(fp_msg_hdr_t) + KNOWN_PAYLOAD_SIZE];
    memset(adv_buf, 0, sizeof(adv_buf));

    fp_msg_hdr_t *p_hdr = (fp_msg_hdr_t *)adv_buf;
    p_hdr->iface_id = TEST_IFACE_ID;
    fp_proto_set_function_type(p_hdr, TEST_FUNC_ID, FP_FRAME_TYPE_RESP);
    p_hdr->status = FP_CMD_STATUS_NOERROR;

    if (a->mode == 0)
    {
        /* T1: matching cmd_id (read from shared var), wrong payload */
        p_hdr->cmd_id = (uint16_t)atomic_load(&g_client_cmd_id);
        memset(adv_buf + sizeof(fp_msg_hdr_t), 0xFFU, KNOWN_PAYLOAD_SIZE);
    }
    else
    {
        /* T2, T8: mismatched cmd_id — stray frame before legitimate reply */
        p_hdr->cmd_id = 0xDEADU;
        memset(adv_buf + sizeof(fp_msg_hdr_t), 0x00U, KNOWN_PAYLOAD_SIZE);
    }

    /* Allocate a CSP packet and inject it directly into the CSP routing queue.
     * Setting id.src = TEST_ATTACKER_NODE lets us test source-address filtering
     * without needing a separate ZMQ node or proxy process. */
    csp_packet_t *p_pkt = csp_buffer_get(sizeof(adv_buf));
    if (NULL == p_pkt)
    {
        printf("[ATTACKER] csp_buffer_get failed\n");
        return NULL;
    }

    memcpy(p_pkt->data, adv_buf, sizeof(adv_buf));
    p_pkt->length = (uint16_t)sizeof(adv_buf);

    /* CSP header: inject to the client's connection (dport = client's sport).
     * id.src = ATTACKER — this is the node the client should reject (F1 fix).
     * Mode 2 uses the addressed node, so the frame reaches the dispatch step. */
    const uint16_t src_node = (a->mode == 2) ? TEST_SERVER_NODE : TEST_ATTACKER_NODE;

    p_pkt->id.pri   = CSP_PRIO_NORM;
    p_pkt->id.src   = src_node;
    p_pkt->id.dst   = TEST_CLIENT_NODE;
    p_pkt->id.dport = client_sport;
    p_pkt->id.sport = TEST_SERVER_PORT;
    p_pkt->id.flags = 0;

    /* The client connection requires CRC32 (CSP_O_CRC32 = CSP_SO_CRC32REQ).
     * csp_send() sets the flag + appends the checksum automatically, but we
     * bypass it via csp_qfifo_write, so we must do both steps manually. */
    p_pkt->id.flags |= CSP_FCRC32;
    csp_crc32_append(p_pkt);

    csp_qfifo_write(p_pkt, &csp_if_lo, NULL);

    printf("[ATTACKER] mode=%d frame injected (cmd_id=0x%04X src=%u sport=%u)\n",
           a->mode, p_hdr->cmd_id, (unsigned)src_node, (unsigned)client_sport);
    return NULL;
}

/* -----------------------------------------------------------------------
 * Client sync thread
 * ----------------------------------------------------------------------- */
typedef struct {
    pthread_barrier_t *p_barrier;
    fp_cmd_status_t    result;
    uint8_t            resp_buf[sizeof(fp_msg_hdr_t) + KNOWN_PAYLOAD_SIZE];
} client_sync_args_t;

static void *client_sync_thread(void *arg)
{
    client_sync_args_t *c = (client_sync_args_t *)arg;

    fp_dispatch_info_t disp_ctx = { 0 };

    /* Use g_client_csp_params so attacker can read p_active_conn after open */
    g_client_csp_params.prio    = CSP_PRIO_NORM;
    g_client_csp_params.dest    = TEST_SERVER_NODE;
    g_client_csp_params.dport   = TEST_SERVER_PORT;
    g_client_csp_params.timeout = REQUEST_TIMEOUT_MS;
    g_client_csp_params.opts    = CSP_O_CRC32; /* server socket requires CRC32 */
    g_client_csp_params.p_active_conn = NULL;

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);

    uint8_t req_buf[sizeof(fp_msg_hdr_t)] = { 0 };

    /* Signal attacker: connection about to open.
     * The attacker fires during the server's 50 ms hold window. */
    pthread_barrier_wait(c->p_barrier);

    c->result = fp_csp_binder_req_sync(
        FP_FRAME_TYPE_REQ,
        &g_client_csp_params,
        test_send_req,
        &disp_ctx,
        req_buf,
        c->resp_buf,
        REQUEST_TIMEOUT_MS);

    return NULL;
}

/* -----------------------------------------------------------------------
 * Client async thread for T3
 * ----------------------------------------------------------------------- */
typedef struct {
    pthread_barrier_t *p_barrier;
    fp_cmd_status_t    launch_status; /* status returned by fp_csp_binder_req_async itself */
} client_async_args_t;

static void *client_async_thread(void *arg)
{
    client_async_args_t *c = (client_async_args_t *)arg;

    fp_dispatch_info_t disp_ctx = { 0 };

    g_client_csp_params.prio    = CSP_PRIO_NORM;
    g_client_csp_params.dest    = TEST_SERVER_NODE;
    g_client_csp_params.dport   = TEST_SERVER_PORT;
    g_client_csp_params.timeout = REQUEST_TIMEOUT_MS;
    g_client_csp_params.opts    = CSP_O_CRC32;
    g_client_csp_params.p_active_conn = NULL;

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);

    uint8_t req_buf[sizeof(fp_msg_hdr_t)] = { 0 };

    pthread_barrier_wait(c->p_barrier);

    c->launch_status = fp_csp_binder_req_async(
        FP_FRAME_TYPE_REQ,
        &g_client_csp_params,
        test_send_req_async,
        &disp_ctx,
        req_buf,
        async_resp_handler,
        REQUEST_TIMEOUT_MS);

    return NULL;
}

/* -----------------------------------------------------------------------
 * Helper: run one sync test (T1 or T2)
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
static int run_sync_test(int mode, const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    atomic_store(&g_client_cmd_id, UINT16_MAX);
    atomic_store(&g_server_handler_fired, 0);

    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, 2); /* client + attacker */

    attacker_args_t    att_args = { .p_barrier = &barrier, .mode = mode };
    client_sync_args_t cli_args = {
        .p_barrier = &barrier,
        .result    = FP_CMD_STATUS_SENDERR
    };
    memset(cli_args.resp_buf, 0, sizeof(cli_args.resp_buf));

    pthread_t att_tid, cli_tid;
    pthread_create(&att_tid, NULL, attacker_thread, &att_args);
    pthread_create(&cli_tid, NULL, client_sync_thread, &cli_args);

    pthread_join(cli_tid, NULL);
    pthread_join(att_tid, NULL);
    pthread_barrier_destroy(&barrier);

    int pass = 0;

    if (mode == 0)
    {
        /* T1: must receive NOERROR with KNOWN_PAYLOAD_BYTE in every payload byte */
        if (cli_args.result != FP_CMD_STATUS_NOERROR)
        {
            printf("[ADV] %s FAIL: status=0x%02X (expected NOERROR)\n",
                   name, (unsigned)cli_args.result);
            pass = 1;
        }
        else
        {
            const uint8_t *p_payload = cli_args.resp_buf + sizeof(fp_msg_hdr_t);
            int payload_ok = 1;
            for (int i = 0; i < (int)KNOWN_PAYLOAD_SIZE; i++)
            {
                if (p_payload[i] != KNOWN_PAYLOAD_BYTE)
                {
                    payload_ok = 0;
                    break;
                }
            }
            if (!payload_ok)
            {
                printf("[ADV] %s FAIL: received spoofed/wrong payload\n", name);
                pass = 1;
            }
            else
            {
                printf("[ADV] %s PASS\n", name);
                pass = 0;
            }
        }
    }
    else
    {
        /* T2: must receive NOERROR (not SENDERR/TIMEOUT) after stray frame */
        if (cli_args.result != FP_CMD_STATUS_NOERROR)
        {
            printf("[ADV] %s FAIL: status=0x%02X (expected NOERROR)\n",
                   name, (unsigned)cli_args.result);
            pass = 1;
        }
        else
        {
            printf("[ADV] %s PASS\n", name);
            pass = 0;
        }
    }

    return pass;
}

/* -----------------------------------------------------------------------
 * Helper: run T3 (async spoof / F1 on async path)
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
static int run_async_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    atomic_store(&g_client_cmd_id, UINT16_MAX);
    atomic_store(&g_server_handler_fired, 0);

    async_result_t result;
    memset(&result, 0, sizeof(result));
    sem_init(&result.done, 0, 0);
    g_async_result = &result;

    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, 2); /* client + attacker */

    attacker_args_t     att_args = { .p_barrier = &barrier, .mode = 0 /* spoof */ };
    client_async_args_t cli_args = { .p_barrier = &barrier, .launch_status = FP_CMD_STATUS_SENDERR };

    pthread_t att_tid, cli_tid;
    pthread_create(&att_tid, NULL, attacker_thread,     &att_args);
    pthread_create(&cli_tid, NULL, client_async_thread, &cli_args);

    pthread_join(cli_tid, NULL);
    pthread_join(att_tid, NULL);
    pthread_barrier_destroy(&barrier);

    /* Wait for the async response handler (or timeout) */
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec  += (REQUEST_TIMEOUT_MS + 500) / 1000;
    deadline.tv_nsec += (long)(((REQUEST_TIMEOUT_MS + 500) % 1000) * 1000000L);
    if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }

    int sem_ret = sem_timedwait(&result.done, &deadline);
    sem_destroy(&result.done);
    g_async_result = NULL;

    int pass = 0;

    if (cli_args.launch_status != FP_CMD_STATUS_NOERROR)
    {
        printf("[ADV] %s FAIL: fp_csp_binder_req_async launch status=0x%02X\n",
               name, (unsigned)cli_args.launch_status);
        pass = 1;
    }
    else if (sem_ret != 0)
    {
        printf("[ADV] %s FAIL: response handler never called (timeout)\n", name);
        pass = 1;
    }
    else if (result.status != FP_CMD_STATUS_NOERROR)
    {
        printf("[ADV] %s FAIL: handler status=0x%02X (expected NOERROR)\n",
               name, (unsigned)result.status);
        pass = 1;
    }
    else
    {
        int payload_ok = 1;
        for (int i = 0; i < (int)KNOWN_PAYLOAD_SIZE; i++)
        {
            if (result.payload[i] != KNOWN_PAYLOAD_BYTE)
            {
                payload_ok = 0;
                break;
            }
        }
        if (!payload_ok)
        {
            printf("[ADV] %s FAIL: received spoofed/wrong payload\n", name);
            pass = 1;
        }
        else
        {
            printf("[ADV] %s PASS\n", name);
            pass = 0;
        }
    }

    return pass;
}

/* -----------------------------------------------------------------------
 * T4: a synchronous request must close its connection exactly once.
 * The sync path closes the connection after the response; it must then clear
 * p_active_conn so the session close handler does not close it again.
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
static int run_sync_close_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    atomic_store(&g_double_close_cnt, 0);

    fp_dispatch_info_t     disp_ctx = { 0 };
    fp_csp_binder_params_t params   = {
        .prio          = CSP_PRIO_NORM,
        .dest          = TEST_SERVER_NODE,
        .dport         = TEST_SERVER_PORT,
        .timeout       = REQUEST_TIMEOUT_MS,
        .opts          = CSP_O_CRC32,
        .p_active_conn = NULL
    };

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);

    uint8_t req_buf[sizeof(fp_msg_hdr_t)] = { 0 };
    uint8_t resp_buf[TEST_RESP_SIZE]      = { 0 };

    fp_cmd_status_t res = fp_csp_binder_req_sync(FP_FRAME_TYPE_REQ, &params, test_send_req,
                                                 &disp_ctx, req_buf, resp_buf, REQUEST_TIMEOUT_MS);

    /* Let the server thread finish with its side of the connection, so its close is counted too. */
    usleep(4U * SERVER_REPLY_HOLD_MS * 1000U);

    const int double_closes = atomic_load(&g_double_close_cnt);
    int       fail          = 0;

    if (FP_CMD_STATUS_NOERROR != res)
    {
        printf("[ADV] %s FAIL: status=0x%02X (expected NOERROR)\n", name, (unsigned)res);
        fail = 1;
    }
    if (0 != double_closes)
    {
        printf("[ADV] %s FAIL: %d double close(s)\n", name, double_closes);
        fail = 1;
    }
    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}

/* -----------------------------------------------------------------------
 * T9: a caller that passes its params to fp directly must not have a stale
 * p_pending_pkt freed.
 * Callers such as a gateway build fp_csp_binder_params_t field by field on the
 * stack and call fp_disp_client_send_req_bounded themselves, without
 * fp_csp_binder_req_sync, so p_pending_pkt holds whatever the stack held. Here it
 * points to a real CSP buffer the test still owns. The binder must clear the field
 * itself: the session close must not free that buffer.
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
static int run_sync_unset_pending_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    csp_packet_t *p_held = csp_buffer_get(0);

    if (NULL == p_held)
    {
        printf("[ADV] %s FAIL: no CSP buffer for the stale pointer\n", name);
        return 1;
    }

    fp_dispatch_info_t     disp_ctx = { 0 };
    fp_csp_binder_params_t params;

    /* only the fields such a caller sets; p_pending_pkt is left stale */
    params.prio          = CSP_PRIO_NORM;
    params.dest          = TEST_SERVER_NODE;
    params.dport         = TEST_SERVER_PORT;
    params.timeout       = REQUEST_TIMEOUT_MS;
    params.opts          = CSP_O_CRC32;
    params.p_active_conn = NULL;
    params.p_user_args   = NULL;
    params.p_pending_pkt = p_held;

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);
    disp_ctx.p_comm_params = &params;

    uint8_t req_buf[sizeof(fp_msg_hdr_t)] = { 0 };
    uint8_t resp_buf[TEST_RESP_SIZE]      = { 0 };

    const int remaining_before = csp_buffer_remaining();

    fp_cmd_status_t res = test_send_req(&disp_ctx, FP_FRAME_TYPE_REQ, req_buf, resp_buf, REQUEST_TIMEOUT_MS);

    /* Let the server thread release its buffers too. */
    usleep(4U * SERVER_REPLY_HOLD_MS * 1000U);

    const int remaining_after = csp_buffer_remaining();
    int       fail            = 0;

    if (FP_CMD_STATUS_NOERROR != res)
    {
        printf("[ADV] %s FAIL: status=0x%02X (expected NOERROR)\n", name, (unsigned)res);
        fail = 1;
    }
    if (remaining_after != remaining_before)
    {
        /* one more free buffer than before: the session close freed the buffer the test holds */
        printf("[ADV] %s FAIL: free CSP buffers %d before, %d after (the held buffer was freed)\n",
               name, remaining_before, remaining_after);
        fail = 1;
    }
    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    csp_buffer_free(p_held);

    return fail;
}

/* -----------------------------------------------------------------------
 * T10: a session closed while a response is still parked frees that response.
 * fp's session tracker calls the deliver handler, which clears p_pending_pkt,
 * before any close, so this test drives the session manager directly: it opens
 * a client session (the open handler connects and clears p_pending_pkt), parks
 * a real CSP buffer as the binder would, and closes the session. The session
 * stays OPENED, so the tracker never touches it.
 * The close must free the parked buffer once and close the connection once.
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
static int run_close_parked_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    atomic_store(&g_double_close_cnt, 0);

    fp_csp_binder_params_t params = { 0 };
    params.prio    = CSP_PRIO_NORM;
    params.dest    = TEST_SERVER_NODE;
    params.dport   = TEST_SERVER_PORT;
    params.timeout = REQUEST_TIMEOUT_MS;
    params.opts    = CSP_O_CRC32;

    fp_dispatch_sys_context_t *const p_sys_ctx = g_server_disp_ctx.p_sys_ctx;

    const int remaining_before = csp_buffer_remaining();

    fp_disp_session_base_t *const p_sess =
        fp_disp_session_mgr_open_session(p_sys_ctx, &params, FP_DISP_SESSION_TYPE_CLIENT);

    if ((NULL == p_sess) || (NULL == params.p_active_conn))
    {
        printf("[ADV] %s FAIL: the client session did not open with a connection\n", name);
        if (NULL != p_sess) { fp_disp_session_mgr_close_session(p_sys_ctx, p_sess); }
        return 1;
    }

    csp_packet_t *const p_parked = csp_buffer_get(0);

    if (NULL == p_parked)
    {
        printf("[ADV] %s FAIL: no CSP buffer to park\n", name);
        fp_disp_session_mgr_close_session(p_sys_ctx, p_sess);
        return 1;
    }

    params.p_pending_pkt = p_parked;

    fp_disp_session_mgr_close_session(p_sys_ctx, p_sess);

    const int remaining_after = csp_buffer_remaining();
    const int double_closes   = atomic_load(&g_double_close_cnt);
    int       fail            = 0;

    if (remaining_after != remaining_before)
    {
        /* one buffer fewer than before: the close did not free the parked response */
        printf("[ADV] %s FAIL: free CSP buffers %d before, %d after (the parked buffer leaked)\n",
               name, remaining_before, remaining_after);
        fail = 1;
    }
    if ((NULL != params.p_pending_pkt) || (NULL != params.p_active_conn))
    {
        printf("[ADV] %s FAIL: the close left p_pending_pkt=%p p_active_conn=%p\n",
               name, (void *)params.p_pending_pkt, (void *)params.p_active_conn);
        fail = 1;
    }
    if (0 != double_closes)
    {
        printf("[ADV] %s FAIL: %d double close(s)\n", name, double_closes);
        fail = 1;
    }
    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}

/* -----------------------------------------------------------------------
 * T5: the async slot-reuse contract an application pool relies on.
 * The callback runs while the connection is still open; afterwards the binder
 * closes it exactly once and only then clears p_active_conn. A pool that
 * treats a slot as free when in_use is false and p_active_conn is NULL
 * therefore never reuses a slot whose connection is still open, and never
 * waits forever for one.
 * ----------------------------------------------------------------------- */
#define T5_UNBOUND_PORT        (11U)   /* no server: the request times out */
#define T5_TIMEOUT_MS          (300U)
#define T5_CLEAR_WAIT_MS       (500U)  /* > a few session-tracker periods */

typedef struct {
    sem_t                   done;
    fp_cmd_status_t         status;
    const csp_conn_t       *p_conn_in_cb;  /* p_active_conn seen inside the callback */
} t5_result_t;

static t5_result_t *g_t5_result = NULL;

static void t5_resp_handler(void                 *p_disp_ctx,
                            uint8_t              *p_untyped_resp,
                            const fp_cmd_status_t cmd_status)
{
    (void)p_untyped_resp;
    if (NULL == g_t5_result) { return; }

    const fp_dispatch_info_t     *p_ctx    = (const fp_dispatch_info_t *)p_disp_ctx;
    const fp_csp_binder_params_t *p_params = (NULL != p_ctx) ? (const fp_csp_binder_params_t *)p_ctx->p_comm_params : NULL;

    g_t5_result->p_conn_in_cb = (NULL != p_params) ? p_params->p_active_conn : NULL;
    g_t5_result->status       = cmd_status;
    sem_post(&g_t5_result->done);
}

/* One async request; expect_status is the status the callback must report.
 * Returns 0 on PASS, non-zero on FAIL. */
static int run_async_close_case(const char *name, uint8_t dport, uint32_t timeout_ms,
                                fp_cmd_status_t expect_status)
{
    printf("\n[ADV] === %s ===\n", name);

    atomic_store(&g_double_close_cnt, 0);
    atomic_store(&g_t5_closed_while_set, 0);

    t5_result_t result = { .status = FP_CMD_STATUS_MAX, .p_conn_in_cb = NULL };
    sem_init(&result.done, 0, 0);
    g_t5_result = &result;

    /* Static: the binder keeps using these after fp_csp_binder_req_async returns. */
    static fp_dispatch_info_t     disp_ctx;
    static fp_csp_binder_params_t params;
    static uint8_t                req_buf[sizeof(fp_msg_hdr_t)];

    memset(&disp_ctx, 0, sizeof(disp_ctx));
    memset(&params, 0, sizeof(params));
    memset(req_buf, 0, sizeof(req_buf));
    params.prio    = CSP_PRIO_NORM;
    params.dest    = TEST_SERVER_NODE;
    params.dport   = dport;
    params.timeout = timeout_ms;
    params.opts    = CSP_O_CRC32;

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);

    g_t5_params = &params;

    fp_cmd_status_t launch = fp_csp_binder_req_async(FP_FRAME_TYPE_REQ, &params, test_send_req_async,
                                                     &disp_ctx, req_buf, t5_resp_handler, timeout_ms);

    int fail = 0;

    if (FP_CMD_STATUS_NOERROR != launch)
    {
        printf("[ADV] %s FAIL: launch status=0x%02X\n", name, (unsigned)launch);
        fail = 1;
    }
    else
    {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec  += (timeout_ms + 1000U) / 1000U;
        deadline.tv_nsec += (long)(((timeout_ms + 1000U) % 1000U) * 1000000L);
        if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }

        if (0 != sem_timedwait(&result.done, &deadline))
        {
            printf("[ADV] %s FAIL: callback never called\n", name);
            fail = 1;
        }
        else
        {
            /* Wait for the binder to clear the pointer (it does so after the callback). */
            uint32_t waited_ms = 0;
            while ((NULL != __atomic_load_n(&params.p_active_conn, __ATOMIC_ACQUIRE)) && (waited_ms < T5_CLEAR_WAIT_MS))
            {
                usleep(1000);
                waited_ms++;
            }

            if (expect_status != result.status)
            {
                printf("[ADV] %s FAIL: callback status=0x%02X (expected 0x%02X)\n",
                       name, (unsigned)result.status, (unsigned)expect_status);
                fail = 1;
            }
            if (NULL == result.p_conn_in_cb)
            {
                printf("[ADV] %s FAIL: p_active_conn already NULL inside the callback\n", name);
                fail = 1;
            }
            if (NULL != params.p_active_conn)
            {
                printf("[ADV] %s FAIL: p_active_conn not cleared %u ms after the callback (slot never free)\n",
                       name, (unsigned)T5_CLEAR_WAIT_MS);
                fail = 1;
            }
            else if (0 == atomic_load(&g_t5_closed_while_set))
            {
                printf("[ADV] %s FAIL: p_active_conn cleared before its connection was closed\n", name);
                fail = 1;
            }
        }
    }

    /* Let the server side finish, so a stray close is counted too. */
    usleep(4U * SERVER_REPLY_HOLD_MS * 1000U);

    const int double_closes = atomic_load(&g_double_close_cnt);
    if (0 != double_closes)
    {
        printf("[ADV] %s FAIL: %d double close(s)\n", name, double_closes);
        fail = 1;
    }

    g_t5_params = NULL;
    g_t5_result = NULL;
    sem_destroy(&result.done);

    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}

/* -----------------------------------------------------------------------
 * T6: the server thread must report alive while it serves a continuous stream.
 * All requests go out on one client connection (one source port). The connection
 * server accepts one connection and every request arrives within the 50 ms timeout
 * of its csp_read loop: the thread does not return to csp_accept during the stream.
 * It must give one alive indication per handled packet; with an indication only
 * before csp_accept the count does not move and the task monitor of the host
 * project resets the system. The connectionless server has no nested loop: it
 * reports once per request at the top of its csp_recvfrom loop, so in that build
 * the test checks only that the count keeps up with the stream.
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
#define T6_STREAM_GAP_MS       (10U)   /* well below the 50 ms read timeout of the server */
#define T6_STREAM_PKT_CNT      (200U)  /* 200 x 10 ms = 2 s, 40 read timeouts */

static int run_stream_alive_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    csp_conn_t *conn = csp_connect(CSP_PRIO_NORM, TEST_SERVER_NODE, TEST_SERVER_PORT, REQUEST_TIMEOUT_MS, CSP_O_CRC32);
    if (NULL == conn)
    {
        printf("[ADV] %s FAIL: csp_connect failed\n", name);
        return 1;
    }

    /* The server thread is idle here (in csp_accept, or in csp_recvfrom in the connectionless build):
     * the earlier tests waited for it to close. */
    atomic_store(&g_t6_handled_cnt, 0);
    const int      accepts_before = atomic_load(&g_accept_cnt);
    const unsigned alive_before   = atomic_load(&g_alive_cnt[TASK_ID_UDP]);

    unsigned sent = 0;
    for (uint32_t i = 0; i < T6_STREAM_PKT_CNT; i++)
    {
        csp_packet_t *p_pkt = csp_buffer_get(sizeof(fp_msg_hdr_t));
        if (NULL != p_pkt)
        {
            fp_msg_hdr_t *p_hdr = (fp_msg_hdr_t *)p_pkt->data;
            memset(p_hdr, 0, sizeof(fp_msg_hdr_t));
            p_hdr->iface_id = TEST_IFACE_ID;
            p_hdr->cmd_id   = (uint16_t)i;
            fp_proto_set_function_type(p_hdr, T6_FUNC_ID, FP_FRAME_TYPE_REQ);
            p_pkt->length = (uint16_t)sizeof(fp_msg_hdr_t);

            csp_send(conn, p_pkt); /* frees the packet */
            sent++;
        }
        usleep(T6_STREAM_GAP_MS * 1000U);
    }

    /* Sample while the server is still in its read loop (the last gap is below the read timeout). */
    const unsigned handled = atomic_load(&g_t6_handled_cnt);
    const unsigned alive   = atomic_load(&g_alive_cnt[TASK_ID_UDP]) - alive_before;
    const int      accepts = atomic_load(&g_accept_cnt) - accepts_before;

    csp_close(conn);

    /* Let the server thread time out and close its side before the process ends. */
    usleep(4U * SERVER_REPLY_HOLD_MS * 1000U);

    printf("[ADV] %s: sent=%u handled=%u alive_indications=%u accepted_connections=%d\n",
           name, sent, handled, alive, accepts);

    int fail = 0;

#ifdef CSP_FP_UDP_CONN_LESS
    const int expected_accepts = 0; /* the connectionless server reads each request from its socket */
#else
    const int expected_accepts = 1; /* the stream stays on one connection */
#endif
    if (expected_accepts != accepts)
    {
        printf("[ADV] %s FAIL: server accepted %d connection(s) (expected %d)\n",
               name, accepts, expected_accepts);
        fail = 1;
    }
    /* Loopback loses no packet: a few may still be in the queue when the counters are read */
    if (handled < ((T6_STREAM_PKT_CNT * 9U) / 10U))
    {
        printf("[ADV] %s FAIL: server handled %u of %u requests\n", name, handled, sent);
        fail = 1;
    }
    /* One indication per handled packet; the last packet may be between its handler and its indication. */
    if ((alive + 1U) < handled)
    {
        printf("[ADV] %s FAIL: %u alive indication(s) for %u handled packets (thread looks dead to the task monitor)\n",
               name, alive, handled);
        fail = 1;
    }
    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}
/* -----------------------------------------------------------------------
 * T7: no application callback runs under the client-session lock.
 * Inside each callback a probe thread looks up a client session, which takes
 * that lock. If the callback ran under the lock, the probe would wait until the
 * callback returned, so the callback would see it time out.
 * ----------------------------------------------------------------------- */
#define T7_PROBE_WAIT_MS       (500U)
#define T7_PROBE_SLOTS         (8U)
/* After the first release, how long to watch for a second one. A second release would come from
 * another tracker pass; 100 periods leaves room for a loaded host. */
#define T7_ONCE_WAIT_MS        (100U * TRACKER_PERIOD_MS)

typedef struct {
    sem_t done;
} t7_probe_t;

/* never destroyed: a probe that timed out finishes later and still posts its semaphore */
static t7_probe_t  g_t7_probes[T7_PROBE_SLOTS];
static atomic_uint g_t7_probe_next = ATOMIC_VAR_INIT(0U);

static void *t7_probe_thread(void *arg)
{
    t7_probe_t  *p_probe = (t7_probe_t *)arg;
    fp_msg_hdr_t hdr;

    memset(&hdr, 0xFF, sizeof(hdr)); /* matches no session; the lookup only needs the lock */
    (void)fp_disp_session_mgr_find_session(g_server_disp_ctx.p_sys_ctx, FP_DISP_SESSION_TYPE_CLIENT, &hdr);
    sem_post(&p_probe->done);
    return NULL;
}

typedef enum {
    T7_PROBE_NOT_RUN = 0, /* the callback did not run (yet) */
    T7_LOCK_FREE,         /* another thread took the client-session lock while the caller waited */
    T7_LOCK_HELD,         /* the probe timed out: the caller held the lock */
    T7_PROBE_ERROR        /* the probe could not start: no free slot, or pthread_create failed */
} t7_probe_res_t;

static t7_probe_res_t t7_probe_lock(void)
{
    const unsigned slot = atomic_fetch_add(&g_t7_probe_next, 1U);
    if (slot >= T7_PROBE_SLOTS) { return T7_PROBE_ERROR; }

    t7_probe_t *p_probe = &g_t7_probes[slot];
    sem_init(&p_probe->done, 0, 0);

    pthread_t      handle;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    const int rc = pthread_create(&handle, &attr, t7_probe_thread, p_probe);
    pthread_attr_destroy(&attr);
    if (0 != rc) { return T7_PROBE_ERROR; }

    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += (long)T7_PROBE_WAIT_MS * 1000000L;
    while (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }

    return (0 == sem_timedwait(&p_probe->done, &deadline)) ? T7_LOCK_FREE : T7_LOCK_HELD;
}

typedef struct {
    sem_t                   released;
    fp_cmd_status_t         status;
    int                     resp_cnt;
    int                     release_cnt;
    t7_probe_res_t          resp_lock;
    t7_probe_res_t          release_lock;
    bool                    conn_closed_at_release; /* p_active_conn was NULL in the release handler */
    void                   *p_released_params;
} t7_result_t;

/* set and cleared by the test thread, read by the callbacks on the binder's threads */
static t7_result_t *_Atomic g_t7_result = NULL;

static void t7_resp_handler(void                 *p_disp_ctx,
                            uint8_t              *p_untyped_resp,
                            const fp_cmd_status_t cmd_status)
{
    (void)p_disp_ctx;
    (void)p_untyped_resp;
    t7_result_t *const p_result = atomic_load(&g_t7_result);
    if (NULL == p_result) { return; }

    p_result->status    = cmd_status;
    p_result->resp_lock = t7_probe_lock();
    p_result->resp_cnt++;
}

static void t7_released_handler(void *p_comm_params)
{
    t7_result_t *const p_result = atomic_load(&g_t7_result);
    if (NULL == p_result) { return; }

    const fp_csp_binder_params_t *p_params = (const fp_csp_binder_params_t *)p_comm_params;

    p_result->p_released_params      = p_comm_params;
    p_result->conn_closed_at_release = (NULL != p_params) && (NULL == p_params->p_active_conn);
    p_result->release_lock           = t7_probe_lock();
    p_result->release_cnt++;
    sem_post(&p_result->released);
}

/* One async request with a release handler. Returns 0 on PASS, non-zero on FAIL. */
static int run_async_lock_case(const char *name, uint8_t dport, uint32_t timeout_ms,
                               fp_cmd_status_t expect_status)
{
    printf("\n[ADV] === %s ===\n", name);

    t7_result_t result;
    memset(&result, 0, sizeof(result));
    result.status = FP_CMD_STATUS_MAX;
    sem_init(&result.released, 0, 0);
    atomic_store(&g_t7_result, &result);

    /* Static: the binder keeps using these after fp_csp_binder_req_async returns. */
    static fp_dispatch_info_t     disp_ctx;
    static fp_csp_binder_params_t params;
    static uint8_t                req_buf[sizeof(fp_msg_hdr_t)];

    memset(&disp_ctx, 0, sizeof(disp_ctx));
    memset(&params, 0, sizeof(params));
    memset(req_buf, 0, sizeof(req_buf));
    params.prio    = CSP_PRIO_NORM;
    params.dest    = TEST_SERVER_NODE;
    params.dport   = dport;
    params.timeout = timeout_ms;
    params.opts    = CSP_O_CRC32;

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);
    disp_ctx.p_on_released = t7_released_handler;

    fp_cmd_status_t launch = fp_csp_binder_req_async(FP_FRAME_TYPE_REQ, &params, test_send_req_async,
                                                     &disp_ctx, req_buf, t7_resp_handler, timeout_ms);

    int fail = 0;

    if (FP_CMD_STATUS_NOERROR != launch)
    {
        printf("[ADV] %s FAIL: launch status=0x%02X\n", name, (unsigned)launch);
        fail = 1;
    }
    else
    {
        const uint32_t wait_ms = timeout_ms + 2U * T7_PROBE_WAIT_MS + 1000U;
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec  += wait_ms / 1000U;
        deadline.tv_nsec += (long)((wait_ms % 1000U) * 1000000L);
        if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }

        if (0 != sem_timedwait(&result.released, &deadline))
        {
            printf("[ADV] %s FAIL: release handler never called\n", name);
            fail = 1;
        }
        else
        {
            /* watch for a second release (see T7_ONCE_WAIT_MS) */
            usleep(T7_ONCE_WAIT_MS * 1000U);

            if (expect_status != result.status)
            {
                printf("[ADV] %s FAIL: callback status=0x%02X (expected 0x%02X)\n",
                       name, (unsigned)result.status, (unsigned)expect_status);
                fail = 1;
            }
            if ((1 != result.resp_cnt) || (1 != result.release_cnt))
            {
                printf("[ADV] %s FAIL: response handler ran %d time(s), release handler %d time(s) (expected 1 each)\n",
                       name, result.resp_cnt, result.release_cnt);
                fail = 1;
            }
            if ((T7_PROBE_ERROR == result.resp_lock) || (T7_PROBE_ERROR == result.release_lock))
            {
                printf("[ADV] %s ERROR: a lock probe could not start (no free probe slot, or pthread_create failed)\n", name);
                fail = 1;
            }
            if (T7_LOCK_HELD == result.resp_lock)
            {
                printf("[ADV] %s FAIL: the response handler ran under the client-session lock\n", name);
                fail = 1;
            }
            if (T7_LOCK_HELD == result.release_lock)
            {
                printf("[ADV] %s FAIL: the release handler ran under the client-session lock\n", name);
                fail = 1;
            }
            if ((void *)&params != result.p_released_params)
            {
                printf("[ADV] %s FAIL: the release handler got other comm params\n", name);
                fail = 1;
            }
            if (!result.conn_closed_at_release)
            {
                printf("[ADV] %s FAIL: the connection was still open in the release handler\n", name);
                fail = 1;
            }
        }
    }

    atomic_store(&g_t7_result, NULL);
    sem_destroy(&result.released);

    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}

/* -----------------------------------------------------------------------
 * T8: a stray frame from the addressed node, with a wrong command ID, arrives
 * while an asynchronous request waits. It passes the source check, so the binder
 * parks it; its dispatch fails, so the binder frees it and keeps the session
 * open. The real reply must then reach the response handler exactly once, and
 * no CSP buffer may be lost.
 * ----------------------------------------------------------------------- */
typedef struct {
    sem_t           done;
    fp_cmd_status_t status;
    atomic_int      resp_cnt;
    uint8_t         payload[KNOWN_PAYLOAD_SIZE];
} t8_result_t;

static t8_result_t *_Atomic g_t8_result = NULL;

static void t8_resp_handler(void                 *p_disp_ctx,
                            uint8_t              *p_untyped_resp,
                            const fp_cmd_status_t cmd_status)
{
    (void)p_disp_ctx;
    t8_result_t *const p_res = atomic_load(&g_t8_result);
    if (NULL == p_res) { return; }

    p_res->status = cmd_status;
    if (NULL != p_untyped_resp)
    {
        memcpy(p_res->payload, p_untyped_resp + sizeof(fp_msg_hdr_t), KNOWN_PAYLOAD_SIZE);
    }
    atomic_fetch_add(&p_res->resp_cnt, 1);
    sem_post(&p_res->done);
}

/* Returns 0 on PASS, non-zero on FAIL. */
static int run_async_stray_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    atomic_store(&g_client_cmd_id, UINT16_MAX);
    atomic_store(&g_server_handler_fired, 0);

    t8_result_t result;
    memset(&result, 0, sizeof(result));
    result.status = FP_CMD_STATUS_MAX;
    sem_init(&result.done, 0, 0);
    atomic_store(&g_t8_result, &result);

    const int free_bufs_before = csp_buffer_remaining();

    /* Static: the binder keeps using it after fp_csp_binder_req_async returns. */
    static fp_dispatch_info_t disp_ctx;
    static uint8_t            req_buf[sizeof(fp_msg_hdr_t)];

    memset(&disp_ctx, 0, sizeof(disp_ctx));
    memset(req_buf, 0, sizeof(req_buf));
    memset(&g_client_csp_params, 0, sizeof(g_client_csp_params)); /* the attacker reads its connection */
    g_client_csp_params.prio    = CSP_PRIO_NORM;
    g_client_csp_params.dest    = TEST_SERVER_NODE;
    g_client_csp_params.dport   = TEST_SERVER_PORT;
    g_client_csp_params.timeout = REQUEST_TIMEOUT_MS;
    g_client_csp_params.opts    = CSP_O_CRC32;

    fp_config_user_assign_sys_context(&disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);

    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, 2); /* this thread + attacker */

    attacker_args_t att_args = { .p_barrier = &barrier, .mode = 2 };
    pthread_t       att_tid;
    int             fail = 0;

    if (0 != pthread_create(&att_tid, NULL, attacker_thread, &att_args))
    {
        printf("[ADV] %s ERROR: could not create the attacker thread\n", name);
        pthread_barrier_destroy(&barrier);
        atomic_store(&g_t8_result, NULL);
        sem_destroy(&result.done);
        return 1;
    }

    pthread_barrier_wait(&barrier);

    fp_cmd_status_t launch = fp_csp_binder_req_async(FP_FRAME_TYPE_REQ, &g_client_csp_params,
                                                     test_send_req_async, &disp_ctx, req_buf,
                                                     t8_resp_handler, REQUEST_TIMEOUT_MS);
    pthread_join(att_tid, NULL);
    pthread_barrier_destroy(&barrier);

    if (FP_CMD_STATUS_NOERROR != launch)
    {
        printf("[ADV] %s FAIL: launch status=0x%02X\n", name, (unsigned)launch);
        fail = 1;
    }
    else
    {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec  += (REQUEST_TIMEOUT_MS + 500U) / 1000U;
        deadline.tv_nsec += (long)(((REQUEST_TIMEOUT_MS + 500U) % 1000U) * 1000000L);
        if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }

        if (0 != sem_timedwait(&result.done, &deadline))
        {
            printf("[ADV] %s FAIL: response handler never called\n", name);
            fail = 1;
        }
        else
        {
            /* a second call, and the server's and binder's buffer frees, come within a few tracker periods */
            usleep(4U * SERVER_REPLY_HOLD_MS * 1000U);

            const int resp_cnt = atomic_load(&result.resp_cnt);
            if (1 != resp_cnt)
            {
                printf("[ADV] %s FAIL: response handler ran %d time(s) (expected 1)\n", name, resp_cnt);
                fail = 1;
            }
            if (FP_CMD_STATUS_NOERROR != result.status)
            {
                printf("[ADV] %s FAIL: handler status=0x%02X (expected NOERROR)\n",
                       name, (unsigned)result.status);
                fail = 1;
            }
            for (uint32_t i = 0; (0 == fail) && (i < KNOWN_PAYLOAD_SIZE); i++)
            {
                if (KNOWN_PAYLOAD_BYTE != result.payload[i])
                {
                    printf("[ADV] %s FAIL: the handler got the stray frame's payload\n", name);
                    fail = 1;
                }
            }
        }
    }

    const int free_bufs_after = csp_buffer_remaining();
    if (free_bufs_after != free_bufs_before)
    {
        printf("[ADV] %s FAIL: %d free CSP buffer(s) before, %d after\n",
               name, free_bufs_before, free_bufs_after);
        fail = 1;
    }

    atomic_store(&g_t8_result, NULL);
    sem_destroy(&result.done);

    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}

/* -----------------------------------------------------------------------
 * CSP router thread: dequeues packets from csp_qfifo and delivers them.
 * Must run for any in-process CSP traffic to work (loopback included).
 * ----------------------------------------------------------------------- */
static void *task_router(void *param)
{
    (void)param;
    while (1) { csp_route_work(); }
    return NULL;
}

static void router_start(void)
{
    pthread_t handle;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&handle, &attr, task_router, NULL);
    pthread_attr_destroy(&attr);
}

/* -----------------------------------------------------------------------
 * Session tracker thread: periodically calls fp_disp_session_mgr_track_sessions
 * so that async client sessions are polled for responses via csp_read(..., 0).
 * Without this thread, fp_csp_binder_session_track_handler is never invoked
 * and async response callbacks never fire.
 * ----------------------------------------------------------------------- */
static void *task_session_tracker(void *param)
{
    fp_dispatch_sys_context_t *p_sys_ctx = (fp_dispatch_sys_context_t *)param;
    struct timespec sleep_ts = { .tv_sec = 0, .tv_nsec = (long)TRACKER_PERIOD_MS * 1000000L };
    while (1)
    {
        fp_disp_session_mgr_track_sessions(p_sys_ctx);
        nanosleep(&sleep_ts, NULL);
    }
    return NULL;
}

static void session_tracker_start(fp_dispatch_sys_context_t *p_sys_ctx)
{
    pthread_t handle;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&handle, &attr, task_session_tracker, p_sys_ctx);
    pthread_attr_destroy(&attr);
}

/* -----------------------------------------------------------------------
 * System init: loopback-only CSP stack — no ZMQ or proxy needed.
 * csp_if_lo (addr=0) is registered by csp_init(); all traffic to dst=0
 * takes the fast loopback path in csp_io.c (bypasses routing table and
 * split-horizon check).
 * ----------------------------------------------------------------------- */
static int init_system(void)
{
    csp_init();
    router_start();

    fp_config_user_init();

    fp_config_user_assign_sys_context(&g_server_disp_ctx, FP_CONFIG_SYS_CTX_TYPE_CSP);
    const fp_csp_binder_sys_cfg_t *p_csp_cfg = fp_csp_binder_get_csp_sys_cfg();
    g_server_disp_ctx.p_sys_ctx->p_send      = p_csp_cfg->p_send;
    g_server_disp_ctx.p_sys_ctx->p_alloc_buf = p_csp_cfg->p_buf_alloc;

    fp_registry_init();
    fp_disp_session_mgr_init(g_server_disp_ctx.p_sys_ctx);

    /* resp_data_max_size is set once here (not by fp_disp_session_mgr_init) */
    for (uint16_t i = 0; i < MAX_CLIENT_SESSIONS_COUNT; i++)
    {
        g_server_disp_ctx.p_sys_ctx->client_session_pools[i].resp_data_max_size =
            (uint32_t)(sizeof(fp_msg_hdr_t) + KNOWN_PAYLOAD_SIZE);
    }

    fp_csp_binder_register_callbacks(g_server_disp_ctx.p_sys_ctx);

    if (!fp_registry_add_fidl_if(&g_test_server_fidl))
    {
        fprintf(stderr, "[ADV] FIDL server registration failed\n");
        return -1;
    }

    if (!fp_registry_add_fidl_if(&g_test_client_fidl))
    {
        fprintf(stderr, "[ADV] FIDL client registration failed\n");
        return -1;
    }

    if (!fp_csp_binder_start())
    {
        fprintf(stderr, "[ADV] fp_csp_binder_start failed\n");
        return -1;
    }

    /* Start the async session tracker — polls csp_read(..., 0) for open async
     * client sessions and invokes fp_csp_binder_session_track_handler. */
    session_tracker_start(g_server_disp_ctx.p_sys_ctx);

    usleep(100000); /* let server threads spin up */
    printf("[ADV] System initialized (server port %u)\n", TEST_SERVER_PORT);
    return 0;
}

/* -----------------------------------------------------------------------
 * T11: the header of the UDP server's reply.
 * A client matches a reply on its header, some clients on the source port alone. The connection
 * server and the connectionless server must give the same header: source port = the server port,
 * destination port = the request's source port, source and destination swapped, the request's
 * priority and the CRC32 flag. Two requests go back to back on one connection (one source port) and
 * one goes on a new connection (a new source port). The request's priority is not
 * the default one, so a reply with a default priority fails.
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
#define T11_PRIO               (CSP_PRIO_HIGH)

static int t11_send_req(csp_conn_t *conn, uint16_t cmd_id)
{
    csp_packet_t *p_pkt = csp_buffer_get(sizeof(fp_msg_hdr_t));
    if (NULL == p_pkt)
    {
        return 1;
    }

    fp_msg_hdr_t *p_hdr = (fp_msg_hdr_t *)p_pkt->data;
    memset(p_hdr, 0, sizeof(fp_msg_hdr_t));
    p_hdr->iface_id = TEST_IFACE_ID;
    p_hdr->cmd_id   = cmd_id;
    fp_proto_set_function_type(p_hdr, TEST_FUNC_ID, FP_FRAME_TYPE_REQ);
    p_pkt->length = (uint16_t)sizeof(fp_msg_hdr_t);

    csp_send(conn, p_pkt); /* frees the packet */
    return 0;
}

static int t11_check_reply(const char *name, csp_conn_t *conn, uint16_t cmd_id)
{
    csp_packet_t *p_rsp = csp_read(conn, REQUEST_TIMEOUT_MS);
    if (NULL == p_rsp)
    {
        printf("[ADV] %s FAIL: no reply to cmd_id=%u\n", name, (unsigned)cmd_id);
        return 1;
    }

    /* csp_conn_dport() is the destination port of the incoming header: the client's own port */
    const unsigned client_sport = (unsigned)csp_conn_dport(conn);
    printf("[ADV] %s: reply cmd_id=%u src=%u:%u dst=%u:%u pri=%u flags=0x%02x (client port %u)\n",
           name, (unsigned)((const fp_msg_hdr_t *)p_rsp->data)->cmd_id,
           (unsigned)p_rsp->id.src, (unsigned)p_rsp->id.sport, (unsigned)p_rsp->id.dst,
           (unsigned)p_rsp->id.dport, (unsigned)p_rsp->id.pri, (unsigned)p_rsp->id.flags, client_sport);

    int fail = 0;

    if ((p_rsp->length < sizeof(fp_msg_hdr_t)) || (((const fp_msg_hdr_t *)p_rsp->data)->cmd_id != cmd_id))
    {
        printf("[ADV] %s FAIL: reply is not the answer to cmd_id=%u\n", name, (unsigned)cmd_id);
        fail = 1;
    }
    if (p_rsp->id.sport != TEST_SERVER_PORT)
    {
        printf("[ADV] %s FAIL: source port %u, expected the server port %u\n",
               name, (unsigned)p_rsp->id.sport, (unsigned)TEST_SERVER_PORT);
        fail = 1;
    }
    if (p_rsp->id.dport != client_sport)
    {
        printf("[ADV] %s FAIL: destination port %u, expected the request's source port %u\n",
               name, (unsigned)p_rsp->id.dport, client_sport);
        fail = 1;
    }
    if ((p_rsp->id.src != TEST_SERVER_NODE) || (p_rsp->id.dst != TEST_CLIENT_NODE))
    {
        printf("[ADV] %s FAIL: addresses %u -> %u, expected %u -> %u\n", name, (unsigned)p_rsp->id.src,
               (unsigned)p_rsp->id.dst, (unsigned)TEST_SERVER_NODE, (unsigned)TEST_CLIENT_NODE);
        fail = 1;
    }
    if (p_rsp->id.pri != T11_PRIO)
    {
        printf("[ADV] %s FAIL: priority %u, expected the request's priority %u\n",
               name, (unsigned)p_rsp->id.pri, (unsigned)T11_PRIO);
        fail = 1;
    }
    if (0U == (p_rsp->id.flags & CSP_FCRC32))
    {
        printf("[ADV] %s FAIL: no CRC32 flag\n", name);
        fail = 1;
    }

    csp_buffer_free(p_rsp);
    return fail;
}

static int run_reply_header_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    int fail = 0;

    /* One source port: two requests back to back on one connection */
    csp_conn_t *conn = csp_connect(T11_PRIO, TEST_SERVER_NODE, TEST_SERVER_PORT, REQUEST_TIMEOUT_MS, CSP_O_CRC32);
    if (NULL == conn)
    {
        printf("[ADV] %s FAIL: csp_connect failed\n", name);
        return 1;
    }
    fail |= t11_send_req(conn, 1101U);
    fail |= t11_send_req(conn, 1102U);
    fail |= t11_check_reply(name, conn, 1101U);
    fail |= t11_check_reply(name, conn, 1102U);
    const int first_sport = csp_conn_dport(conn);
    csp_close(conn);

    /* A new source port: a new connection */
    conn = csp_connect(T11_PRIO, TEST_SERVER_NODE, TEST_SERVER_PORT, REQUEST_TIMEOUT_MS, CSP_O_CRC32);
    if (NULL == conn)
    {
        printf("[ADV] %s FAIL: second csp_connect failed\n", name);
        return 1;
    }
    if (csp_conn_dport(conn) == first_sport)
    {
        printf("[ADV] %s FAIL: the second connection has the same source port %d\n", name, first_sport);
        fail = 1;
    }
    fail |= t11_send_req(conn, 1103U);
    fail |= t11_check_reply(name, conn, 1103U);
    csp_close(conn);

    /* Let the server thread time out and close its side before the process ends. */
    usleep(4U * SERVER_REPLY_HOLD_MS * 1000U);

    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}

#if defined(CSP_FP_UDP_CONN_LESS) && (CSP_USE_RDP)
/* -----------------------------------------------------------------------
 * T12: an RDP packet on the port of the connectionless UDP server.
 * The router gives a connectionless socket every packet for its port, RDP ones too. The server
 * must not dispatch a packet with the RDP flag as an FP request. The test injects a valid FP
 * request with the RDP flag from a connectionless client port: no reply may come. The same
 * request without the flag must be answered, so the silence is due to the flag alone.
 * Returns 0 on PASS, non-zero on FAIL.
 * ----------------------------------------------------------------------- */
#define T12_CLIENT_PORT        (14U)   /* bindable (at most CSP_PORT_MAX_BIND), not a server port, not T5_UNBOUND_PORT */
#define T12_NO_REPLY_WAIT_MS   (4U * SERVER_REPLY_HOLD_MS)

static void t12_inject_req(uint16_t cmd_id, uint8_t extra_flags)
{
    csp_packet_t *p_pkt = csp_buffer_get(sizeof(fp_msg_hdr_t));
    if (NULL == p_pkt)
    {
        return;
    }

    fp_msg_hdr_t *p_hdr = (fp_msg_hdr_t *)p_pkt->data;
    memset(p_hdr, 0, sizeof(fp_msg_hdr_t));
    p_hdr->iface_id = TEST_IFACE_ID;
    p_hdr->cmd_id   = cmd_id;
    fp_proto_set_function_type(p_hdr, TEST_FUNC_ID, FP_FRAME_TYPE_REQ);
    p_pkt->length = (uint16_t)sizeof(fp_msg_hdr_t);

    p_pkt->id.pri   = CSP_PRIO_NORM;
    p_pkt->id.src   = TEST_CLIENT_NODE;
    p_pkt->id.dst   = TEST_SERVER_NODE;
    p_pkt->id.dport = TEST_SERVER_PORT;
    p_pkt->id.sport = T12_CLIENT_PORT;
    p_pkt->id.flags = (uint8_t)(CSP_FCRC32 | extra_flags);
    csp_crc32_append(p_pkt);

    csp_qfifo_write(p_pkt, &csp_if_lo, NULL);
}

static int run_rdp_to_conn_less_test(const char *name)
{
    printf("\n[ADV] === %s ===\n", name);

    int          fail = 0;
    csp_socket_t sock = { .opts = CSP_SO_CONN_LESS };

    if ((CSP_ERR_NONE != csp_bind(&sock, T12_CLIENT_PORT)) || (CSP_ERR_NONE != csp_listen(&sock, 1)))
    {
        printf("[ADV] %s FAIL: cannot open client port %u\n", name, (unsigned)T12_CLIENT_PORT);
        return 1;
    }

    t12_inject_req(1201U, CSP_FRDP);
    csp_packet_t *p_rsp = csp_recvfrom(&sock, T12_NO_REPLY_WAIT_MS);
    if (NULL != p_rsp)
    {
        printf("[ADV] %s FAIL: the server answered a packet with the RDP flag (cmd_id=%u)\n", name,
               (unsigned)((const fp_msg_hdr_t *)p_rsp->data)->cmd_id);
        csp_buffer_free(p_rsp);
        fail = 1;
    }

    t12_inject_req(1202U, 0U);
    p_rsp = csp_recvfrom(&sock, REQUEST_TIMEOUT_MS);
    if (NULL == p_rsp)
    {
        printf("[ADV] %s FAIL: no reply to the same request without the RDP flag\n", name);
        fail = 1;
    }
    else
    {
        if (((const fp_msg_hdr_t *)p_rsp->data)->cmd_id != 1202U)
        {
            printf("[ADV] %s FAIL: reply cmd_id=%u, expected 1202\n", name,
                   (unsigned)((const fp_msg_hdr_t *)p_rsp->data)->cmd_id);
            fail = 1;
        }
        csp_buffer_free(p_rsp);
    }

    (void)csp_socket_close(&sock);

    if (0 == fail)
    {
        printf("[ADV] %s PASS\n", name);
    }

    return fail;
}
#endif

int main(void)
{
    printf("[ADV] Adversarial test starting...\n");

    if (init_system() != 0)
    {
        fprintf(stderr, "[ADV] System init FAILED\n");
        return EXIT_FAILURE;
    }

    int failures = 0;
    failures += run_sync_test(0, "T1 (sync spoof / F1)");
    failures += run_sync_test(1, "T2 (sync DoS / F2)");
    failures += run_async_test("T3 (async spoof / F1 async path)");
    failures += run_sync_close_test("T4 (sync path closes its connection once)");
    failures += run_async_close_case("T5a (async reply: close once, then clear)",
                                     TEST_SERVER_PORT, REQUEST_TIMEOUT_MS, FP_CMD_STATUS_NOERROR);
    failures += run_async_close_case("T5b (async timeout: close once, then clear)",
                                     T5_UNBOUND_PORT, T5_TIMEOUT_MS, FP_CMD_STATUS_TIMEOUT);
    failures += run_stream_alive_test("T6 (server alive indication during a continuous stream)");
    failures += run_async_lock_case("T7a (async reply: handlers run without the lock)",
                                    TEST_SERVER_PORT, REQUEST_TIMEOUT_MS, FP_CMD_STATUS_NOERROR);
    failures += run_async_lock_case("T7b (async timeout: handlers run without the lock)",
                                    T5_UNBOUND_PORT, T5_TIMEOUT_MS, FP_CMD_STATUS_TIMEOUT);
    failures += run_async_stray_test("T8 (async stray frame from the addressed node: kept, freed, reply delivered once)");
    failures += run_sync_unset_pending_test("T9 (sync request with params set field by field: stale pending packet not freed)");
    failures += run_close_parked_test("T10 (session closed with a response still parked: response freed once)");
    failures += run_reply_header_test("T11 (reply header of the UDP server: fixed and new source port)");
#if defined(CSP_FP_UDP_CONN_LESS) && (CSP_USE_RDP)
    failures += run_rdp_to_conn_less_test("T12 (RDP packet on the connectionless UDP server port: not dispatched)");
#endif

    if (failures > 0)
    {
        fprintf(stderr, "[ADV] %d test(s) FAILED\n", failures);
        return EXIT_FAILURE;
    }

    printf("[ADV] All tests PASSED\n");
    return EXIT_SUCCESS;
}
