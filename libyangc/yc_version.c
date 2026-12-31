/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 */

#include "slaxconfig.h"
#include "yangc.h"

const char *
yc_version (void)
{
    return LIBSLAX_VERSION LIBSLAX_VERSION_EXTRA;
}
