/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, December 2026
 *
 * Data type names.
 */

#include <string.h>

#include <libback/back_data.h>

static const char *back_data_type_names[BACK_DATA_TYPE_MAX] = {
    [BACK_DATA_TYPE_NONE] = "",
    [BACK_DATA_TYPE_STRING] = "string",
    [BACK_DATA_TYPE_INT64] = "int64",
    [BACK_DATA_TYPE_UINT64] = "uint64",
    [BACK_DATA_TYPE_DOUBLE] = "double",
    [BACK_DATA_TYPE_BOOLEAN] = "boolean",
};

const char *
back_data_type (back_data_type_t type)
{
    if (type >= BACK_DATA_TYPE_MAX)
        return "";

    return back_data_type_names[type];
}

int
back_data_type_by_name (const char *name)
{
    int type;

    if (name == NULL || name[0] == '\0')
        return BACK_DATA_TYPE_NONE;

    for (type = BACK_DATA_TYPE_NONE + 1; type < BACK_DATA_TYPE_MAX;
         type += 1) {
        if (strcmp(name, back_data_type_names[type]) == 0)
            return type;
    }

    return -1;
}
