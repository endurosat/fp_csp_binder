/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_fp.h  @brief Fake FP dispatcher: records the requests that the FP server dispatches. */
#ifndef FAKE_FP_H
#define FAKE_FP_H

#ifdef __cplusplus
extern "C" {
#endif

void fake_fp_reset(void);
int  fake_fp_count(void);
int  fake_fp_request_id(int index);

#ifdef __cplusplus
}
#endif

#endif /* FAKE_FP_H */
