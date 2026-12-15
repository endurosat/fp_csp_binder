/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_fp.c  @brief Fake fp functions that the binder calls. */
#include "fake_fp.h"

#include <string.h>

#include "fp_disp.h"
#include "fp_proto.h"

static const fp_user_session_callbacks_t *p_registered_callbacks;

const fp_user_session_callbacks_t *fake_fp_callbacks(void)
{
    return p_registered_callbacks;
}

void fp_disp_session_mgr_register_callbacks(fp_dispatch_sys_context_t *const         p_sys_ctx,
                                            const fp_user_session_callbacks_t *const p_callbacks)
{
    (void)p_sys_ctx;
    p_registered_callbacks = p_callbacks;
}

bool fp_disp_execute(fp_dispatch_info_t *p_disp_ctx)
{
    (void)p_disp_ctx;
    return false;
}

void fp_proto_get_func_attributes(const fp_msg_hdr_t *const p_fp_hdr, fp_proto_func_attr_t *const p_attr)
{
    (void)p_fp_hdr;
    memset(p_attr, 0, sizeof(*p_attr));
}
