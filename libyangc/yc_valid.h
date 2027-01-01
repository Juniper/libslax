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
 * The validator: checks instance data against a compiled schema db.
 * See build/plans/yangc.rst.
 */

#ifndef LIBSLAX_YC_VALID_H
#define LIBSLAX_YC_VALID_H

#include <stdio.h>
#include <stdint.h>

#include "yangc.h"
#include "yc_data.h"

typedef struct yc_valid_s yc_valid_t;

/* Content classes */
typedef uint8_t yc_vclass_t;
#define YC_VC_CONFIG    0	/* A configuration datastore */
#define YC_VC_DATA      1	/* Configuration and state */
#define YC_VC_RPC_INPUT 2
#define YC_VC_RPC_OUTPUT 3
#define YC_VC_ACTION_INPUT 4
#define YC_VC_ACTION_OUTPUT 5
#define YC_VC_NOTIFICATION 6
#define YC_VC_YANGDATA  7	/* Instances of rc:yang-data structures */
#define YC_VC_STRUCTURE 8	/* Instances of sx:structure structures */

/* Rule sets */
typedef uint8_t yc_vrules_t;
#define YC_VR_FULL      0	/* A valid data tree (RFC 7950 8.1) */
#define YC_VR_PARTIAL   1	/* The properties of all data trees only */
#define YC_VR_EDIT      2	/* PARTIAL plus the edit-config rules */

typedef unsigned yc_vflags_t;
#define YC_VF_STRICT_ORDER	(1<<0)	/* Misordered keys/parameters are errors */
#define YC_VF_FIRST_ERROR	(1<<1)	/* Stop at the first error */
#define YC_VF_ADD_DEFAULTS	(1<<2)	/* Remember defaults for adding */
#define YC_VF_SET_DATA_TYPE	(1<<3)	/* Tag valid values with their type */
#define YC_VF_CHECK_ANYDATA	(1<<4)	/* Check anydata contents */
#define YC_VF_STRICT_FILTER	(1<<5)	/* Unknown filter names are errors */

/* error-type */
#define YC_ET_APPLICATION	0
#define YC_ET_RPC		1
#define YC_ET_PROTOCOL		2
#define YC_ET_TRANSPORT		3

/* error-severity */
#define YC_ES_ERROR		0
#define YC_ES_WARNING		1

/* error-tag (RFC 6241 Appendix A) */
#define YC_ETAG_IN_USE			0
#define YC_ETAG_INVALID_VALUE		1
#define YC_ETAG_TOO_BIG			2
#define YC_ETAG_MISSING_ATTRIBUTE	3
#define YC_ETAG_BAD_ATTRIBUTE		4
#define YC_ETAG_UNKNOWN_ATTRIBUTE	5
#define YC_ETAG_MISSING_ELEMENT		6
#define YC_ETAG_BAD_ELEMENT		7
#define YC_ETAG_UNKNOWN_ELEMENT		8
#define YC_ETAG_UNKNOWN_NAMESPACE	9
#define YC_ETAG_ACCESS_DENIED		10
#define YC_ETAG_LOCK_DENIED		11
#define YC_ETAG_RESOURCE_DENIED		12
#define YC_ETAG_ROLLBACK_FAILED		13
#define YC_ETAG_DATA_EXISTS		14
#define YC_ETAG_DATA_MISSING		15
#define YC_ETAG_OPERATION_NOT_SUPPORTED	16
#define YC_ETAG_OPERATION_FAILED	17
#define YC_ETAG_MALFORMED_MESSAGE	18
#define YC_ETAG_MAX			19

#define YC_ERROR_INFO_MAX 4

typedef struct yc_einfo_s {
    const char *yei_name;	/* bad-element, bad-attribute, ... */
    const char *yei_value;
} yc_einfo_t;

/* One error; the strings belong to the validator until it is closed */
typedef struct yc_error_s {
    int yer_type;		/* YC_ET_* */
    int yer_severity;		/* YC_ES_* */
    int yer_tag;		/* YC_ETAG_* */
    const char *yer_app_tag;	/* Or NULL */
    const char *yer_message;
    const char *yer_path;	/* Instance-identifier, module names */
    const char *yer_path_nc;	/* Every step prefixed, for XML */
    const char *yer_nsdecls;	/* The xmlns attributes yer_path_nc needs */
    yc_dnode_t yer_dnode;	/* The data, or NULL */
    unsigned yer_line;		/* Line of the data, or 0 */
    yc_einfo_t yer_info[YC_ERROR_INFO_MAX];
    unsigned yer_info_count;
} yc_error_t;

typedef void (*yc_error_func_t)(void *ctx, const yc_error_t *errp);

/* Return the name of an error-tag */
const char *
yc_error_tag_name (int tag);

/* Open a validator on a schema db, reading data through "ops" */
yc_valid_t *
yc_valid_open (yc_db_t *dbp, const yc_data_ops_t *ops, void *ctx);

void
yc_valid_close (yc_valid_t *vh);

/* Call "func" for each error as it is found; the errors are kept too */
void
yc_valid_set_error_func (yc_valid_t *vh, yc_error_func_t func, void *ctx);

/* Stop after this many errors (0: no limit) */
void
yc_valid_set_max_errors (yc_valid_t *vh, unsigned max);

/* The running datastore, which input must and leafref may read */
void
yc_validate_set_reference (yc_valid_t *vh, yc_dnode_t running);

/*
 * Validate.  Each returns the number of errors (warnings are not
 * counted), or -1 if validation could not run.  The errors of earlier
 * calls are discarded first.
 *
 * "top" holds the content: for CONFIG and DATA it is the element
 * (config, data) whose children are the top-level nodes; for YANGDATA
 * and STRUCTURE it is an element whose children are instances of the
 * yang-data or structure (and "/" in their must and when is that element);
 * for the other
 * classes it is the rpc, action or notification element itself.
 */
int
yc_validate (yc_valid_t *vh, yc_dnode_t top, yc_vclass_t cls,
             yc_vrules_t rules, yc_vflags_t flags);

/* CONFIG with the FULL rules */
int
yc_validate_datastore (yc_valid_t *vh, yc_dnode_t top, yc_vflags_t flags);

/* An <rpc> element, see yc_netconf.c */
int
yc_validate_request (yc_valid_t *vh, yc_dnode_t rpc, yc_vflags_t flags);

/* An <rpc-reply>; "request" is the <rpc> it answers, or NULL */
int
yc_validate_reply (yc_valid_t *vh, yc_dnode_t reply, yc_dnode_t request,
                   yc_vflags_t flags);

/* A <notification> element */
int
yc_validate_notification (yc_valid_t *vh, yc_dnode_t notif, yc_vflags_t flags);

/* The number of entries (errors and warnings) */
unsigned
yc_valid_error_count (yc_valid_t *vh);

unsigned
yc_valid_warning_count (yc_valid_t *vh);

/* Return entry number "index", counted from 0 */
const yc_error_t *
yc_valid_error (yc_valid_t *vh, unsigned index);

/*
 * Add the defaults and non-presence containers found by the last
 * validation to the caller's data.  Needs YC_VF_ADD_DEFAULTS and
 * a data adapter with ydo_add_child.
 */
int
yc_data_add_defaults (yc_valid_t *vh);

/*
 * Applying edit-config (yc_edit.c).  The target is changed in place,
 * so pass a copy of the datastore.
 */
typedef uint8_t yc_defop_t;
#define YC_DO_MERGE     0
#define YC_DO_REPLACE   1
#define YC_DO_NONE      2

typedef uint8_t yc_testopt_t;
#define YC_TO_TEST_THEN_SET 0	/* Validate the result, set only if valid */
#define YC_TO_SET       1	/* Set without validating the result */
#define YC_TO_TEST_ONLY 2	/* Validate, never set */

typedef uint8_t yc_erropt_t;
#define YC_EO_STOP      0	/* Stop at the first error */
#define YC_EO_CONTINUE  1	/* Report errors and continue */
#define YC_EO_ROLLBACK  2	/* Any error discards the result */

typedef struct yc_edit_opts_s {
    yc_defop_t yeo_defop;
    yc_testopt_t yeo_test;
    yc_erropt_t yeo_error;
    yc_vflags_t yeo_flags;
} yc_edit_opts_t;

/* Fill in the defaults: merge, test-then-set, stop-on-error */
void
yc_edit_opts_init (yc_edit_opts_t *opts);

/*
 * Apply the <config> element "config" (valid under the EDIT rules) to
 * the datastore under "target".  Errors are added to the validator's
 * list.  Returns the number of errors, or -1 if it could not run.
 * *commitp says whether the changed data is to be kept; if not, the
 * caller discards the target.
 */
int
yc_edit_apply (yc_valid_t *vh, yc_dnode_t target, yc_dnode_t config,
               const yc_edit_opts_t *opts, int *commitp);

/*
 * Validate and apply a request: "req" is an <rpc> holding an
 * <edit-config>, an <edit-config> or a <config>.  The options are read
 * from the request, except that "opts" supplies those it lacks.  The
 * running datastore given to yc_validate_set_reference is not changed.
 */
int
yc_edit_request (yc_valid_t *vh, yc_dnode_t target, yc_dnode_t req,
                 const yc_edit_opts_t *opts, int *commitp);

typedef uint8_t yc_eformat_t;
#define YC_EF_TEXT      0
#define YC_EF_XML       1	/* NETCONF rpc-error */
#define YC_EF_JSON      2	/* RFC 8040 errors */

/* Print the errors and warnings; "source" names the file for text */
void
yc_valid_print_errors (yc_valid_t *vh, FILE *fp, yc_eformat_t format,
                       const char *source);

#endif /* LIBSLAX_YC_VALID_H */
