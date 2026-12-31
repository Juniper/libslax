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
 * libyangc: YANG compiler and NETCONF validator.  See
 * build/plans/yangc.rst.
 */

#ifndef LIBSLAX_YANGC_H
#define LIBSLAX_YANGC_H

#include <stdio.h>
#include <stdint.h>

/*
 * The yangc library API.  Compiling YANG into a schema db is here;
 * validating and editing data against a db is in yc_valid.h, and the
 * data access callbacks are in yc_data.h.
 */

struct yc_db_s;
typedef struct yc_db_s yc_db_t;		/* The schema db (opaque) */

typedef struct yc_modset_s yc_modset_t;	/* Modules being compiled (opaque) */
typedef struct yc_modinfo_s yc_modinfo_t; /* One module or submodule (opaque) */

/*
 * Return the library's version string.
 */
const char *
yc_version (void);

/*
 * Diagnostics.  These are process-wide settings.
 */

/* Set "[no-]id" or "error" (as for "-W"); return -1 if not understood */
int
yc_diag_option (const char *arg);

/* Stop reporting after "max" messages per file (0 is no limit) */
void
yc_diag_set_max_errors (unsigned max);

/* Prefix each message with its message id */
void
yc_diag_set_show_ids (int show);

/*
 * The schema db.  yc_db_open() makes a db for compiling, in the named
 * file, or in memory if the name is NULL.  yc_db_open_ro() opens a
 * finished db for validating; it is refused (NULL, with the reason in
 * *whyp) if it is damaged, from another version, or was never
 * finished.
 */
yc_db_t *
yc_db_open (const char *filename);

yc_db_t *
yc_db_open_ro (const char *filename, const char **whyp);

void
yc_db_close (yc_db_t *dbp);

/* Print the db contents */
void
yc_db_dump (yc_db_t *dbp, FILE *fp);

/*
 * Parse one file and check its syntax only, reporting to stderr.
 * Return the number of errors.  The statement tree is printed to "fp"
 * if it is not NULL and there were no errors.
 */
unsigned
yc_parse_check (yc_db_t *dbp, const char *filename, FILE *fp);

/*
 * Compiling.  A module set holds the modules loaded from the named
 * files plus everything they import and include.
 */
#define YC_GF_IETF_ORDER (1<<0)		/* Out-of-order statements are errors */
#define YC_GF_STRICT_XPATH (1<<1)	/* Reject SLAX syntax in XPath */

yc_modset_t *
yc_modset_open (yc_db_t *dbp, unsigned gflags);

void
yc_modset_close (yc_modset_t *msp);

/* Add a directory to the module search path ("-p") */
void
yc_modset_add_path (yc_modset_t *msp, const char *dir);

/* Request that "name" or "name@revision" be implemented ("-i") */
void
yc_modset_add_implemented (yc_modset_t *msp, const char *name);

/* Record a "module:feat1,feat2" feature selection ("-F") */
void
yc_modset_add_features (yc_modset_t *msp, const char *spec);

/*
 * Parse and check a named file; it is implemented.  Returns NULL if
 * the file could not be parsed at all.  Imports and includes are
 * followed by yc_modset_run().
 */
yc_modinfo_t *
yc_modset_load_file (yc_modset_t *msp, const char *path);

/* Load everything the named files need, then check the whole set */
void
yc_modset_run (yc_modset_t *msp);

/* Print the messages of every file, in load order; return error count */
unsigned
yc_modset_flush (yc_modset_t *msp, FILE *fp);

/* Return the number of errors in a module */
unsigned
yc_modinfo_errors (yc_modinfo_t *mip);

/*
 * Write the compiled schema of a module set to its db.  Call it only
 * when there were no errors.  Return 0 on success.
 */
int
yc_store_write (yc_modset_t *msp);

/*
 * Show a module, as its statement tree, as YANG, or as YIN.
 */
typedef uint8_t yc_show_t;
#define YC_SHOW_STMTS	0	/* The statement tree */
#define YC_SHOW_YANG	1	/* YANG text */
#define YC_SHOW_YIN	2	/* YIN (XML) */

void
yc_modinfo_show (yc_modset_t *msp, yc_modinfo_t *mip, yc_show_t what,
                 FILE *fp);

/*
 * Dump the parts of a module set, for debugging.  "what" is a mask
 * of YC_DUMP_* values; they are printed in the order listed.
 */
#define YC_DUMP_MODULES	(1<<0)	/* The modules loaded */
#define YC_DUMP_DEFS	(1<<1)	/* Typedefs, groupings, identities, ... */
#define YC_DUMP_TYPES	(1<<2)	/* Resolved types */
#define YC_DUMP_TREE	(1<<3)	/* The schema tree */
#define YC_DUMP_TREE_DETAIL (1<<4) /* The schema tree, with detail */
#define YC_DUMP_FINISH	(1<<5)	/* Checks done at the end of compiling */
#define YC_DUMP_XPATH	(1<<6)	/* Parsed XPath expressions */

void
yc_modset_dump_parts (yc_modset_t *msp, unsigned what, FILE *fp);

/*
 * Check the values in "in" (one "type-path value" per line) against
 * their types, reporting to "out".
 */
void
yc_modset_check_values (yc_modset_t *msp, FILE *in, FILE *out);

#endif /* LIBSLAX_YANGC_H */
