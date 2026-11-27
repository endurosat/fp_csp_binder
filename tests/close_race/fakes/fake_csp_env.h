/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_csp_env.h  @brief Addresses and the CAN interface of the close-race test network. */
#ifndef FAKE_CSP_ENV_H
#define FAKE_CSP_ENV_H

#include <csp/csp.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FAKE_SERVER_ADDR (5U)  /**< CSP address of the node that runs the FP server (CSP_SERVICE_CFG_OWN_ADDRESS) */
#define FAKE_CLIENT_ADDR (2U)  /**< CSP address of the test client */
#define FAKE_CLIENT_PORT (18U) /**< source port of the test client; the same port for all requests */

extern csp_iface_t fake_can_iface;

#ifdef __cplusplus
}
#endif

#endif /* FAKE_CSP_ENV_H */
