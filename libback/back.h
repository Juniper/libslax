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
 * Backing technologies.  A libxml2 node's back_type says what backs
 * it (a libnus store, ...), back_reference is the object it stands
 * for, and back_handle is the back type's data for that object's
 * doc.  Each back type has an entry in back_info_table, giving its
 * name and its operations.  Callers use the back_op_* functions,
 * which dispatch on the node's back_type; every entry has every
 * operation (a no-op when the back type has nothing to do), so
 * callers never test for one.
 *
 * Each operation has an _ARGS macro (its parameter list) and a
 * _PASS macro (those parameters as call arguments), so the typedef,
 * the dispatcher and the no-op stay in step.
 */

#ifndef LIBBACK_BACK_H
#define LIBBACK_BACK_H

#include <libxml/tree.h>
#include <libback/back_data.h>

typedef unsigned short back_type_t; /* What backs a node (BACK_TYPE_*) */

#define BACK_TYPE_NONE	0	/* Nothing; the node is libxml2's own */
#define BACK_TYPE_NUS	1	/* A libnus store node handle (libpin) */
#define BACK_TYPE_MAX	2	/* Number of back types */

/* What back_op_update_node is reporting (flags) */
typedef unsigned int back_update_t;

#define BACK_UPDATE_DATA_TYPE	(1<<0) /* The node's data_type changed */

/* A libxml2 node backed by this type has changed */
#define BACK_OP_UPDATE_NODE_ARGS xmlNodePtr nodep, back_update_t what
#define BACK_OP_UPDATE_NODE_PASS nodep, what
typedef void (*back_update_node_func_t)(BACK_OP_UPDATE_NODE_ARGS);

typedef struct back_info_s {
    const char *bi_name;	/* Name of the back type (e.g. "libnus") */
    back_update_node_func_t bi_update_node; /* A node has changed */
} back_info_t;

extern back_info_t back_info_table[BACK_TYPE_MAX];

/*
 * Install the operations for a back type.  A NULL operation in
 * "bip" keeps the no-op; bi_name is ignored, since the table names
 * every type already.
 */
void
back_info_register (back_type_t type, const back_info_t *bip);

/*
 * Tell nodep's back type that nodep has changed; "what" says how
 * (BACK_UPDATE_*).
 */
static inline void
back_op_update_node (BACK_OP_UPDATE_NODE_ARGS)
{
    back_info_table[xmlNodeGetBackType(nodep)]
	.bi_update_node(BACK_OP_UPDATE_NODE_PASS);
}

#endif /* LIBBACK_BACK_H */
