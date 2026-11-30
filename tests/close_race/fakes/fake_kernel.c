/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file fake_kernel.c
 * @brief Deterministic fake RTOS (coroutines, virtual time, scripted preemption) and the libcsp
 *        OS layer on top of it (csp_queue_*, csp_mutex_*, csp_get_ms). See fake_kernel.h.
 */

#define _GNU_SOURCE
#include "fake_kernel.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

#include <csp/csp.h>
#include <csp/arch/csp_queue.h>
#include <csp/arch/csp_time.h>

#include "csp_qfifo.h"

#define FK_STACK_SZ   (256U * 1024U)
#define FK_MAX_QUEUES (64)
#define FK_MAX_EVENTS (16)
#define FK_MAX_MUTEX  (4)
#define FK_TRACE_SZ   (128U * 1024U)
#define FK_NO_TASK    (-1)

typedef enum
{
    TS_UNUSED = 0,
    TS_READY,
    TS_RUNNING,
    TS_BLOCKED
} task_state_t;

/* The generic (POSIX) branch of csp/arch/csp_queue.h declares this type as opaque. */
struct pthread_queue_s
{
    bool     used;
    int      length;
    size_t   item_size;
    int      count;
    int      head;
    uint8_t *p_items;
    char     name[32];
};

typedef struct
{
    task_state_t state;
    ucontext_t   ctx;
    void        *p_stack;
    void (*entry)(void *);
    void       *arg;
    const void *p_wait_obj;
    bool        has_deadline;
    uint32_t    deadline;
    uint64_t    ready_seq;
    uint64_t    block_seq;
} fk_tcb_t;

typedef struct
{
    bool     used;
    uint32_t t;
    void (*fn)(void *);
    void *arg;
} fk_event_t;

typedef struct
{
    const void *p_id;
    int         owner;
} fk_mutex_t;

static ucontext_t             k_ctx;
static fk_tcb_t               tasks[FK_TASK_MAX];
static int                    cur = FK_NO_TASK;
static uint32_t               now_ms;
static uint64_t               seq;
static struct pthread_queue_s queues[FK_MAX_QUEUES];
static fk_event_t             events[FK_MAX_EVENTS];
static fk_mutex_t             mutexes[FK_MAX_MUTEX];
static char                   trace_buf[FK_TRACE_SZ];
static size_t                 trace_len;
static const char *const      task_name[FK_TASK_MAX] = { "router", "server" };

static struct
{
    bool      armed;
    bool      fired;
    fk_task_t victim;
    uint32_t  from;
    unsigned  n;
    unsigned  count;
} rule;

static struct
{
    bool      set;
    uint32_t  t;
    fk_task_t first;
} first_rule;

/*
 ***************************************************************************************************
 * INTERNAL ROUTINES
 ***************************************************************************************************
 */

static void trace(const char *fmt, ...)
{
    if (trace_len >= (FK_TRACE_SZ - 256U))
    {
        return;
    }

    int n = snprintf(&trace_buf[trace_len], FK_TRACE_SZ - trace_len, "t=%u %s: ", (unsigned)now_ms,
                     (cur >= 0) ? task_name[cur] : "kernel");
    trace_len += (size_t)n;

    va_list ap;
    va_start(ap, fmt);
    n = vsnprintf(&trace_buf[trace_len], FK_TRACE_SZ - trace_len, fmt, ap);
    va_end(ap);
    trace_len += (size_t)n;
    trace_buf[trace_len++] = '\n';
    trace_buf[trace_len]   = '\0';
}

static void make_ready(int id)
{
    tasks[id].state      = TS_READY;
    tasks[id].p_wait_obj = NULL;
    tasks[id].ready_seq  = ++seq;
}

/* Called at the start of every fake OS call. The scripted preemption happens here. */
static void point(const char *op, const char *obj)
{
    if (cur < 0)
    {
        return;
    }

    if (rule.armed && ((int)rule.victim == cur) && (now_ms >= rule.from))
    {
        rule.count++;

        if (rule.count == rule.n)
        {
            int me     = cur;
            rule.armed = false;
            rule.fired = true;
            trace("** preempted before its OS call %u (%s %s)", rule.n, op, obj);
            make_ready(me);
            swapcontext(&tasks[me].ctx, &k_ctx);
        }
    }

    trace("%s %s", op, obj);
}

static void block_on(const void *p_obj, bool has_deadline, uint32_t deadline)
{
    int me                 = cur;
    tasks[me].state        = TS_BLOCKED;
    tasks[me].p_wait_obj   = p_obj;
    tasks[me].has_deadline = has_deadline;
    tasks[me].deadline     = deadline;
    tasks[me].block_seq    = ++seq;
    swapcontext(&tasks[me].ctx, &k_ctx);
}

static void wake_one(const void *p_obj)
{
    int best = FK_NO_TASK;

    for (int i = 0; i < FK_TASK_MAX; i++)
    {
        if ((tasks[i].state == TS_BLOCKED) && (tasks[i].p_wait_obj == p_obj))
        {
            if ((best < 0) || (tasks[i].block_seq < tasks[best].block_seq))
            {
                best = i;
            }
        }
    }

    if (best >= 0)
    {
        make_ready(best);
    }
}

static void trampoline(void)
{
    int me = cur;
    tasks[me].entry(tasks[me].arg);
    trace("task returned");
    tasks[me].state = TS_UNUSED;
    swapcontext(&tasks[me].ctx, &k_ctx);
}

static int pick_ready(void)
{
    int best = FK_NO_TASK;

    for (int i = 0; i < FK_TASK_MAX; i++)
    {
        if ((tasks[i].state == TS_READY) && ((best < 0) || (tasks[i].ready_seq < tasks[best].ready_seq)))
        {
            best = i;
        }
    }

    return best;
}

static fk_mutex_t *find_mutex(const void *p_id)
{
    for (int i = 0; i < FK_MAX_MUTEX; i++)
    {
        if (mutexes[i].p_id == p_id)
        {
            return &mutexes[i];
        }
    }

    for (int i = 0; i < FK_MAX_MUTEX; i++)
    {
        if (mutexes[i].p_id == NULL)
        {
            mutexes[i].p_id  = p_id;
            mutexes[i].owner = FK_NO_TASK;
            return &mutexes[i];
        }
    }

    abort();
}

/*
 ***************************************************************************************************
 * TEST API
 ***************************************************************************************************
 */

void fk_reset(void)
{
    for (int i = 0; i < FK_TASK_MAX; i++)
    {
        free(tasks[i].p_stack);
    }

    for (int i = 0; i < FK_MAX_QUEUES; i++)
    {
        free(queues[i].p_items);
    }

    memset(tasks, 0, sizeof(tasks));
    memset(queues, 0, sizeof(queues));
    memset(events, 0, sizeof(events));
    memset(mutexes, 0, sizeof(mutexes));
    memset(&rule, 0, sizeof(rule));
    memset(&first_rule, 0, sizeof(first_rule));
    cur          = FK_NO_TASK;
    now_ms       = 0U;
    seq          = 0U;
    trace_len    = 0U;
    trace_buf[0] = '\0';
}

void fk_task_create(fk_task_t id, void (*entry)(void *), void *arg)
{
    fk_tcb_t *p = &tasks[id];

    p->p_stack = malloc(FK_STACK_SZ);
    getcontext(&p->ctx);
    p->ctx.uc_stack.ss_sp   = p->p_stack;
    p->ctx.uc_stack.ss_size = FK_STACK_SZ;
    p->ctx.uc_link          = &k_ctx;
    makecontext(&p->ctx, trampoline, 0);
    p->entry = entry;
    p->arg   = arg;
    make_ready((int)id);
}

uint32_t fk_now(void)
{
    return now_ms;
}

void fk_at(uint32_t t_ms, void (*fn)(void *), void *arg)
{
    for (int i = 0; i < FK_MAX_EVENTS; i++)
    {
        if (!events[i].used)
        {
            events[i] = (fk_event_t){ .used = true, .t = t_ms, .fn = fn, .arg = arg };
            return;
        }
    }

    abort();
}

void fk_sleep_until(uint32_t t_ms)
{
    static const char sleep_obj = 0; /* wait object that nothing wakes: only the deadline ends the sleep */

    point("sleep", "handler");

    if ((cur >= 0) && (t_ms > now_ms))
    {
        block_on(&sleep_obj, true, t_ms);
    }
}

void fk_first_at(uint32_t t_ms, fk_task_t first)
{
    first_rule.set   = true;
    first_rule.t     = t_ms;
    first_rule.first = first;
}

void fk_preempt(fk_task_t victim, uint32_t from_ms, unsigned n)
{
    rule.armed  = (n > 0U);
    rule.fired  = false;
    rule.victim = victim;
    rule.from   = from_ms;
    rule.n      = n;
    rule.count  = 0U;
}

bool fk_preempt_fired(void)
{
    return rule.fired;
}

void fk_run_until(uint32_t t_end_ms)
{
    for (;;)
    {
        int id = pick_ready();

        if (id >= 0)
        {
            cur             = id;
            tasks[id].state = TS_RUNNING;
            swapcontext(&k_ctx, &tasks[id].ctx);
            cur = FK_NO_TASK;
            continue;
        }

        /* All tasks wait: go to the next event or deadline. */
        bool     found = false;
        uint32_t next  = 0U;

        for (int i = 0; i < FK_MAX_EVENTS; i++)
        {
            if (events[i].used && (!found || (events[i].t < next)))
            {
                next  = events[i].t;
                found = true;
            }
        }

        for (int i = 0; i < FK_TASK_MAX; i++)
        {
            if ((tasks[i].state == TS_BLOCKED) && tasks[i].has_deadline && (!found || (tasks[i].deadline < next)))
            {
                next  = tasks[i].deadline;
                found = true;
            }
        }

        if (!found || (next > t_end_ms))
        {
            now_ms = (now_ms < t_end_ms) ? t_end_ms : now_ms;
            return;
        }

        now_ms = (next > now_ms) ? next : now_ms;

        for (int i = 0; i < FK_MAX_EVENTS; i++)
        {
            if (events[i].used && (events[i].t <= now_ms))
            {
                events[i].used = false;
                events[i].fn(events[i].arg);
            }
        }

        for (int i = 0; i < FK_TASK_MAX; i++)
        {
            if ((tasks[i].state == TS_BLOCKED) && tasks[i].has_deadline && (tasks[i].deadline <= now_ms))
            {
                make_ready(i);
            }
        }

        if (first_rule.set && (first_rule.t == now_ms) && (tasks[first_rule.first].state == TS_READY))
        {
            tasks[first_rule.first].ready_seq = 0U;
            first_rule.set                    = false;
        }
    }
}

void fk_queue_name(const void *handle, const char *name)
{
    struct pthread_queue_s *q = (struct pthread_queue_s *)(uintptr_t)handle;

    if (q != NULL)
    {
        (void)snprintf(q->name, sizeof(q->name), "%s", name);
    }
}

const char *fk_trace(void)
{
    return trace_buf;
}

/*
 ***************************************************************************************************
 * LIBCSP OS LAYER (csp/arch/csp_queue.h, csp/arch/csp_time.h, src/csp_semaphore.h)
 ***************************************************************************************************
 */

csp_queue_handle_t csp_queue_create_static(int length, size_t item_size, char *buffer, csp_static_queue_t *queue)
{
    (void)buffer;
    (void)queue;

    for (int i = 0; i < FK_MAX_QUEUES; i++)
    {
        struct pthread_queue_s *q = &queues[i];

        if (!q->used)
        {
            q->used      = true;
            q->length    = length;
            q->item_size = item_size;
            q->count     = 0;
            q->head      = 0;
            q->p_items   = calloc((size_t)length, item_size);
            if (item_size == sizeof(csp_qfifo_t))
            {
                (void)snprintf(q->name, sizeof(q->name), "router_fifo");
            }
            else if (length == CSP_BUFFER_COUNT)
            {
                (void)snprintf(q->name, sizeof(q->name), "buffer_pool");
            }
            else
            {
                (void)snprintf(q->name, sizeof(q->name), "queue%d", i);
            }
            return q;
        }
    }

    abort();
}

static int queue_put(csp_queue_handle_t q, const void *value)
{
    if (q->count >= q->length)
    {
        return CSP_QUEUE_ERROR;
    }

    int tail = (q->head + q->count) % q->length;
    memcpy(&q->p_items[(size_t)tail * q->item_size], value, q->item_size);
    q->count++;
    wake_one(q);
    return CSP_QUEUE_OK;
}

int csp_queue_enqueue(csp_queue_handle_t handle, const void *value, uint32_t timeout)
{
    (void)timeout; /* no caller in the test needs a blocking send */
    point("send", handle->name);
    return queue_put(handle, value);
}

int csp_queue_enqueue_isr(csp_queue_handle_t handle, const void *value, int *pxTaskWoken)
{
    if (pxTaskWoken != NULL)
    {
        *pxTaskWoken = 0;
    }

    return queue_put(handle, value);
}

int csp_queue_dequeue(csp_queue_handle_t handle, void *buf, uint32_t timeout)
{
    char op[32];
    (void)snprintf(op, sizeof(op), (timeout == CSP_MAX_TIMEOUT) ? "receive(wait forever)" : "receive(wait %u)", (unsigned)timeout);
    point(op, handle->name);

    const bool     has_deadline = (timeout != CSP_MAX_TIMEOUT);
    const uint32_t deadline     = now_ms + timeout;
    bool           waited       = false;

    for (;;)
    {
        if (handle->count > 0)
        {
            if (waited)
            {
                trace("  receive %s: woken, gets an item", handle->name);
            }
            memcpy(buf, &handle->p_items[(size_t)handle->head * handle->item_size], handle->item_size);
            handle->head = (handle->head + 1) % handle->length;
            handle->count--;
            return CSP_QUEUE_OK;
        }

        if ((timeout == 0U) || (cur < 0) || (has_deadline && (now_ms >= deadline)))
        {
            if (timeout != 0U)
            {
                trace("  receive %s timed out", handle->name);
            }
            return CSP_QUEUE_ERROR;
        }

        block_on(handle, has_deadline, deadline);
        waited = true;
    }
}

int csp_queue_dequeue_isr(csp_queue_handle_t handle, void *buf, int *pxTaskWoken)
{
    if (pxTaskWoken != NULL)
    {
        *pxTaskWoken = 0;
    }

    if (handle->count == 0)
    {
        return CSP_QUEUE_ERROR;
    }

    memcpy(buf, &handle->p_items[(size_t)handle->head * handle->item_size], handle->item_size);
    handle->head = (handle->head + 1) % handle->length;
    handle->count--;
    return CSP_QUEUE_OK;
}

int csp_queue_size(csp_queue_handle_t handle)
{
    point("size", handle->name);
    return handle->count;
}

int csp_queue_size_isr(csp_queue_handle_t handle)
{
    return handle->count;
}

int csp_queue_free(csp_queue_handle_t handle)
{
    return handle->length - handle->count;
}

void csp_queue_empty(csp_queue_handle_t handle)
{
    handle->count = 0;
    handle->head  = 0;
}

uint32_t csp_get_ms(void)
{
    return now_ms;
}

uint32_t csp_get_ms_isr(void)
{
    return now_ms;
}

/* Mutex of the close-race fix (src/csp_semaphore.h). The parameters are void * on purpose: this file
 * must also link with the libcsp code before the fix, which has no csp_mutex_t type. */
void csp_mutex_init(void *mutex)
{
    fk_mutex_t *m = find_mutex(mutex);
    m->owner      = FK_NO_TASK;
}

int csp_mutex_lock(void *mutex, unsigned int timeout)
{
    (void)timeout;
    point("lock", "conn_lock");

    fk_mutex_t *m = find_mutex(mutex);

    if ((cur >= 0) && (m->owner == cur))
    {
        trace("  DEADLOCK: the task locks a mutex that it holds");
        abort();
    }

    while ((cur >= 0) && (m->owner >= 0))
    {
        trace("  lock: wait for %s", task_name[m->owner]);
        block_on(mutex, false, 0U);
    }

    m->owner = cur;
    return 0;
}

int csp_mutex_unlock(void *mutex)
{
    point("unlock", "conn_lock");

    fk_mutex_t *m = find_mutex(mutex);
    m->owner      = FK_NO_TASK;
    wake_one(mutex);
    return 0;
}
