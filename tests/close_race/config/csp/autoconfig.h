/*
 * SPDX-FileCopyrightText: 2026 ENDUROSAT EAD
 * SPDX-License-Identifier: LicenseRef-EnduroSat-1.0
 */

/* Host unit test csp/autoconfig.h, with the settings of a typical target build. Only the OS
 * selection differs: the test uses the generic (POSIX) type branch and replaces the OS layer
 * with fakes. */
#define CSP_POSIX 1
#define CSP_ZEPHYR 0
#define CSP_FREERTOS 0
#define CSP_WINDOWS 0
#define HAVE_ENDIAN_H 1

#define CSP_HAVE_STDIO 1
#define CSP_ENABLE_CSP_PRINT 0
#define CSP_PRINT_STDIO 0

#define CSP_REPRODUCIBLE_BUILDS 0

#define CSP_QFIFO_LEN 15
#define CSP_PORT_MAX_BIND 16
#define CSP_CONN_RXQUEUE_LEN 32
#define CSP_CONN_MAX 15
#define CSP_BUFFER_SIZE 800
#define CSP_BUFFER_COUNT 64
#define CSP_RDP_MAX_WINDOW 5
#define CSP_RTABLE_SIZE 10

#define CSP_USE_RDP 1
#define CSP_USE_HMAC 1
#define CSP_USE_PROMISC 1
#define CSP_USE_RTABLE 1
#define CSP_BUFFER_ZERO_CLEAR 1
#define CSP_TRACEROUTE 0

#define CSP_HAVE_LIBSOCKETCAN 0
#define CSP_HAVE_LIBZMQ 0

#define CSP_FIXUP_V1_ZMQ_LITTLE_ENDIAN 1
