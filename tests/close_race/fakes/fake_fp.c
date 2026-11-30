/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/** @file fake_fp.c  @brief Fake fp_disp_execute(): records byte 0 of each request (the request id). */
#include "fake_fp.h"
#include "fake_kernel.h"
#include "fp_disp.h"
#include "fp_proto.h"

#include <string.h>

#define FAKE_FP_MAX (16)

static int      ids[FAKE_FP_MAX];
static int      count;
static int      busy_id = -1;
static uint32_t busy_until_ms;

void fake_fp_reset(void)
{
    count   = 0;
    busy_id = -1;
}

void fake_fp_set_busy_until(int request_id, uint32_t t_ms)
{
    busy_id       = request_id;
    busy_until_ms = t_ms;
}

int fake_fp_count(void)
{
    return count;
}

int fake_fp_request_id(int index)
{
    return ((index >= 0) && (index < count)) ? ids[index] : -1;
}

bool fp_disp_execute(fp_dispatch_info_t *p_disp_ctx)
{
    if (count < FAKE_FP_MAX)
    {
        ids[count++] = p_disp_ctx->p_data[0];
    }

    if (p_disp_ctx->p_data[0] == busy_id)
    {
        fk_sleep_until(busy_until_ms);
    }

    return true;
}

/* The binder's trace helper reads the frame attributes; the test does not trace, so no values are needed */
void fp_proto_get_func_attributes(const fp_msg_hdr_t *const p_fp_hdr, fp_proto_func_attr_t *const p_attr)
{
    (void)p_fp_hdr;
    memset(p_attr, 0, sizeof(*p_attr));
}
