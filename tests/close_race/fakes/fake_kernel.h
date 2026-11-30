/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/**
 * @file fake_kernel.h
 * @brief Deterministic fake RTOS for host unit tests of the CSP router and the FP-CSP binder.
 *
 * The fake runs each task as a coroutine (ucontext) on one host thread. There are no real
 * threads and no sleeps. Time is virtual (ms). A task runs until it blocks in a fake OS call
 * (queue receive, mutex lock) or until a scripted preemption point. This lets a test put one
 * task's step at an exact place inside the other task's step and repeat it.
 *
 * Preemption points: every fake OS call (csp_queue_*, csp_mutex_*) that a task makes is one
 * point. fk_preempt(victim, from_ms, n) makes the victim give the CPU to the other ready task at
 * its n-th point at or after from_ms. This models a FreeRTOS tick with time slicing between two
 * tasks of equal priority (the CSP router and the FP servers are both osPriorityNormal).
 *
 * The fake also implements the libcsp OS layer: csp_queue_*, csp_mutex_*, csp_get_ms.
 */

#ifndef FAKE_KERNEL_H
#define FAKE_KERNEL_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum
{
    FK_ROUTER = 0,
    FK_SERVER = 1,
    FK_TASK_MAX
} fk_task_t;

/** @brief Remove all tasks, queues, events and rules. Set the time to 0. */
void fk_reset(void);

/** @brief Create a task. The entry must not return. */
void fk_task_create(fk_task_t id, void (*entry)(void *), void *arg);

/** @brief Virtual time in ms. */
uint32_t fk_now(void);

/** @brief Call fn(arg) in kernel context (not in a task) at time t_ms. */
void fk_at(uint32_t t_ms, void (*fn)(void *), void *arg);

/** @brief Block the calling task until t_ms (a busy request handler); returns at once in kernel context or when
 *  t_ms is not in the future. */
void fk_sleep_until(uint32_t t_ms);

/** @brief When several tasks become ready at t_ms, let the task first run first. */
void fk_first_at(uint32_t t_ms, fk_task_t first);

/** @brief The victim gives the CPU to the other ready task at its n-th OS call at or after from_ms (n >= 1). */
void fk_preempt(fk_task_t victim, uint32_t from_ms, unsigned n);

/** @brief True when the preemption rule of fk_preempt() fired. */
bool fk_preempt_fired(void);

/** @brief Run the tasks until all are blocked and the next event is after t_end_ms. */
void fk_run_until(uint32_t t_end_ms);

/** @brief Give a queue a name for the trace. */
void fk_queue_name(const void *handle, const char *name);

/** @brief Text log of the OS calls of the tasks (for failure messages). */
const char *fk_trace(void);

#ifdef __cplusplus
}
#endif

#endif /* FAKE_KERNEL_H */
