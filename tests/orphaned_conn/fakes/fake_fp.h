/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_fp.h  @brief Fake fp session manager: keeps the session callbacks that the binder registers. */
#ifndef FAKE_FP_H
#define FAKE_FP_H

#include "fp_disp_session_mgr.h"

/** @brief The callbacks of the last fp_disp_session_mgr_register_callbacks() call, or NULL */
const fp_user_session_callbacks_t *fake_fp_callbacks(void);

#endif /* FAKE_FP_H */
