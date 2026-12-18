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
 * Data types.  The type of the value a node holds, tracked in memory
 * only (never written as XML), so JSON output and xutil:node-type()
 * see it.  These are the definitive values: libxml/tree.h defines
 * XML_DATA_TYPE_* as BACK_DATA_TYPE_*, so types pass between libxml2
 * and a back type's store without mapping.
 *
 * This header needs nothing from libxml2, so libbxml and libnus,
 * which build before libback, can include it.
 */

#ifndef LIBBACK_BACK_DATA_H
#define LIBBACK_BACK_DATA_H

#include <stdint.h>

typedef uint8_t back_data_type_t; /* Data type of a node (BACK_DATA_TYPE_*) */

#define BACK_DATA_TYPE_NONE	0 /* No type recorded */
#define BACK_DATA_TYPE_STRING	1 /* A string, or mixed content */
#define BACK_DATA_TYPE_INT64	2 /* A whole number in int64 range */
#define BACK_DATA_TYPE_UINT64	3 /* A whole number above INT64_MAX */
#define BACK_DATA_TYPE_DOUBLE	4 /* Any other number */
#define BACK_DATA_TYPE_BOOLEAN	5 /* true or false */
#define BACK_DATA_TYPE_MAX	6 /* Number of data types */

/*
 * The name of a data type, as xutil:node-type() reports it; "" for
 * BACK_DATA_TYPE_NONE and for any value out of range.
 */
const char *
back_data_type (back_data_type_t type);

/*
 * The data type with the given name, or -1 if there is none.  "" (or
 * NULL) is BACK_DATA_TYPE_NONE.
 */
int
back_data_type_by_name (const char *name);

/* Is "type" one that JSON writes bare (a number or boolean)? */
static inline int
back_data_type_is_bare (back_data_type_t type)
{
    return type == BACK_DATA_TYPE_INT64
	|| type == BACK_DATA_TYPE_UINT64
	|| type == BACK_DATA_TYPE_DOUBLE
	|| type == BACK_DATA_TYPE_BOOLEAN;
}

#endif /* LIBBACK_BACK_DATA_H */
