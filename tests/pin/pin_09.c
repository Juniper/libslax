/*
 * Copyright (c) 2016-2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, October 2026
 *
 * pin_09.c -- like pin_08.c, but with slaxEnable(1) called before
 * compiling, so that libslax's pin_dyn_ops_t provider is registered
 * with libpin (pin_set_dyn_ops()).  This lets xfdo_find_function calls
 * for "slax:"/"bit:"-prefixed functions actually resolve, exercising
 * the eager (slax:) and dynamically-loaded (bit:) extension paths
 * through libpin's compile pipeline, not just through libslax's own
 * XSLT-based tests.  "trace" sends slax:trace output to stderr, as
 * slaxproc's -t does, but without the clock.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stddef.h>
#include <unistd.h>
#include <string.h>
#include <err.h>
#include <sys/types.h>
#include <limits.h>

#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xpathInternals.h>
#include <libxml/xmlsave.h>
#include <libxslt/xslt.h>

#include <libpsu/psulog.h>
#include <parrotdb/pacommon.h>
#include <parrotdb/paconfig.h>
#include <parrotdb/pammap.h>
#include <libnus/nus_common.h>
#include <libnus/nus_workspace.h>
#include <libpin/pin_rules.h>
#include <libnus/nus_tree.h>
#include <libpin/pin_parse.h>
#include <libpin/pin_filter.h>
#include <libpin/pin_compile.h>

#include <libslax/slax.h>
#include "slaxinternals.h"
#include "pin_test.h"


/*
 * Write one slax:trace record to the FILE in 'vfp': a node as
 * formatted XML, otherwise the message.
 */
static void
pin09_trace (void *vfp, xmlNodePtr nodep, const char *fmt, ...)
{
    FILE *fp = vfp;

    if (nodep) {
        fprintf(fp, "XML Content (%d)\n", xmlNodeGetType(nodep));
        fflush(fp);

        xmlSaveCtxt *handle = xmlSaveToFd(fileno(fp), NULL,
                                          XML_SAVE_FORMAT | XML_SAVE_NO_DECL);
        if (handle) {
            xmlSaveTree(handle, nodep);
            xmlSaveFlush(handle);
            xmlSaveClose(handle);
        }

    } else {
        va_list vap;

        va_start(vap, fmt);
        vfprintf(fp, fmt, vap);
        va_end(vap);
    }

    fprintf(fp, "\n");
    fflush(fp);
}

static const char *
check_arg (const char *arg, const char *name)
{
    if (arg == NULL)
	errx(1, "missing argument for '%s'", name);
    return arg;
}

int
main (int argc, char **argv)
{
    const char *opt_xslt = NULL;
    const char *opt_xml = NULL;
    const char *opt_db = NULL;
    nus_action_type_t opt_action = PIA_DISCARD;
    int opt_quiet = 0;
    int opt_dump = 0;
    int opt_clean = 0;
    int opt_debug = 0;
    int opt_passthru = 1;
    int opt_slax = 0;
    int opt_rtfs = 0;
    int opt_trace = 0;
    int opt_errcount = 0;

    argc = xo_parse_args(argc, argv);
    if (argc < 0)
	xo_err(1, "pin_09: argument issue");

    for (int i = 1; argv[i]; i++) {
	const char *cp = argv[i];

	if (strcmp(cp, "input") == 0 || strcmp(cp, "file") == 0) {
	    opt_xslt = check_arg(argv[++i], "xslt filename");
	} else if (strcmp(cp, "xml") == 0) {
	    opt_xml = check_arg(argv[++i], "xml filename");
	} else if (strcmp(cp, "action") == 0) {
	    const char *a = check_arg(argv[++i], "action");
	    opt_action = (strcmp(a, "save") == 0) ? PIA_SAVE : PIA_DISCARD;
	} else if (strcmp(cp, "dump") == 0) {
	    opt_dump = 1;
	} else if (strcmp(cp, "quiet") == 0) {
	    opt_quiet = 1;
	} else if (strcmp(cp, "clean") == 0) {
	    opt_clean = 1;
	} else if (strcmp(cp, "debug") == 0) {
	    opt_debug = 1;
	} else if (strcmp(cp, "slax") == 0) {
	    opt_slax = 1;
	} else if (strcmp(cp, "rtfs") == 0) {
	    opt_rtfs = 1;
	} else if (strcmp(cp, "trace") == 0) {
	    opt_trace = 1;
	} else if (strcmp(cp, "errcount") == 0) {
	    opt_errcount = 1;
	} else if (strcmp(cp, "passthru") == 0) {
	    opt_passthru = 1;
	} else if (strcmp(cp, "nopassthru") == 0) {
	    opt_passthru = 0;
	} else if (strcmp(cp, "db") == 0) {
	    opt_db = check_arg(argv[++i], "db filename");
	}
    }

    if (opt_xslt == NULL)
	errx(1, "missing required 'input' argument");

    if (!opt_quiet)
	psu_log_enable(1);

    if (opt_db == NULL)
        opt_db = pin_test_tmp_file("pin09", "sxb");

    if (opt_clean)
	unlink(opt_db);

    /* Registers libxslt's own extension elements, such as redirect:write */
    xsltInit();
    slaxEnable(1);

    if (opt_trace)
        slaxTraceEnable(pin09_trace, stderr);

    /* "rtfs" restores the RTF type and the ":=" node-set() wrap */
    if (opt_rtfs) {
	xmlXPathSetRtfType(XPATH_XSLT_TREE);
	slaxSetUseRtfs(TRUE);
    }

    xmlDocPtr docp;
    if (opt_slax) {
	FILE *fp = fopen(opt_xslt, "r");
	if (fp == NULL)
	    err(1, "file open failed for '%s'", opt_xslt);

	docp = slaxLoadFile(opt_xslt, fp, NULL, 0);
	fclose(fp);
    } else
	docp = xmlReadFile(opt_xslt, NULL, 0);

    if (docp == NULL)
	errx(1, "load failed for '%s'", opt_xslt);

    if (opt_xml == NULL)
	errx(1, "missing required 'xml' argument");

    /*
     * Resolve a bare xml filename (no slashes) relative to the XSLT
     * file's directory, same as pin_08.c.
     */
    char xml_path[PATH_MAX];
    if (strchr(opt_xml, '/') == NULL) {
	const char *slash = strrchr(opt_xslt, '/');
	if (slash) {
	    size_t dirlen = slash - opt_xslt + 1;
	    snprintf(xml_path, sizeof(xml_path), "%.*s%s",
		     (int) dirlen, opt_xslt, opt_xml);
	    opt_xml = xml_path;
	}
    }

    pa_mmap_t *pmp = pa_mmap_open(opt_db, "pin09", 0, 0644);
    if (pmp == NULL)
	errx(1, "%s: pa_mmap_open failed", opt_db);

    nus_workspace_t *workp = nus_workspace_open(pmp, "pin09");
    if (workp == NULL)
	errx(1, "%s: nus_workspace_open failed", opt_db);

    xo_filter_t *xfp = pin_filter_create(NULL, workp);
    pin_rulebook_t *rb = pin_rulebook_setup(workp, NULL, "pin09");

    /* "rtfs" also restores the refusal to step into a fragment */
    pin_rulebook_set_rtfs(rb, opt_rtfs);

    int count = pin_compile(docp, xfp, rb, opt_action, 0);

    /* Extension functions build their transform context from it */
    slaxDynSetPinScript(docp);

    if (count < 0)
	errx(1, "pin_compile failed");

    printf("compiled %d pattern%s\n", count, count == 1 ? "" : "s");

    pin_parse_t *parsep = pin_parse_open(pmp, workp, "pin09", opt_xml, 0);
    if (parsep == NULL)
	errx(1, "%s: pin_parse_open failed", opt_xml);

    if (opt_debug)
	pin_parse_flags_set(parsep, PIN_PF_DEBUG);

    pin_parse_passthru(parsep, opt_passthru);
    pin_parse_set_filter(parsep, xfp);
    pin_parse_set_rulebook(parsep, rb);

    /* Output is written as it is made */
    if (opt_dump && pin_parse_add_output_xml(parsep, stdout) < 0)
	errx(1, "pin_parse_add_output_xml failed");

    pin_parse(parsep);

    if (opt_errcount)
	fprintf(stderr, "run-time errors: %u\n",
		pin_parse_error_count(parsep));

    pin_parse_destroy(parsep);
    pin_filter_destroy(xfp);
    pin_rulebook_close(rb);
    nus_workspace_close(workp);
    pa_mmap_close(pmp);

    slaxEnable(SLAX_CLEANUP);

    return 0;
}
