/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fp_csp_binder_os.h  @brief Host unit test OS port of fp_csp_binder (tasks of the fake kernel). */
#ifndef FP_CSP_BINDER_OS_H
#define FP_CSP_BINDER_OS_H

#include <assert.h>
#include <stdbool.h>

#define ES_TRACE_ERROR(...) ((void)0)
#define ES_TRACE_WARN(...)  ((void)0)
#define ES_TRACE_INFO(...)  ((void)0)
#define ES_TRACE_DEBUG(...) ((void)0)

#define BREAK_ASSERT(cond) assert(cond)
#define CRIT_ASSERT(cond)  assert(cond)

#define FP_CSP_BINDER_OS_SERVER_CFG_FIELDS \
    void (*p_thread_func)(void *);         \
    bool thread_started;

#endif /* FP_CSP_BINDER_OS_H */
