/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_csp.h  @brief Fake CSP API: counts the connections that csp_connect() opens and csp_close() closes. */
#ifndef FAKE_CSP_H
#define FAKE_CSP_H

#ifdef __cplusplus
extern "C" {
#endif

void fake_csp_reset(void);
/** @brief Connections opened and not closed yet */
int fake_csp_open_conn_cnt(void);
/** @brief csp_close() calls on a connection that was already closed */
int fake_csp_double_close_cnt(void);

#ifdef __cplusplus
}
#endif

#endif /* FAKE_CSP_H */
