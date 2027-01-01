/*
 * Copyright (c) 2016-2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, August 2026
 *
 * pin_08.c -- test for-each streaming dispatch.
 *
 * Compiles an XSLT stylesheet containing <xsl:for-each select="..."> inside
 * a template body.  Templates with a for-each body are compiled as SAVE with
 * a state transition that, within the matched element's children, saves only
 * the selected elements and discards the rest.
 *
 * Command-line args (one set per '#' line in each .in file):
 *   input <xslt_file>    XSLT stylesheet (passed automatically by run-tests.sh)
 *   xml <xml_file>       XML document to parse
 *   modes                enumerate modes in the stylesheet, then exit
 *   action save|save-simple|discard
 *                        action for non-foreach matched templates
 *                        (default: discard); "save-simple" keeps an
 *                        element's attributes as one raw string
 *   passthru             pass unmatched elements through to output (default)
 *   nopassthru           discard unmatched elements instead of passing through
 *   dump                 emit parsed tree as XML to stdout after parsing
 *   quiet                suppress debug logging
 *   clean                delete the mmap backing file before opening
 *   debug                enable PIN_PF_DEBUG on the parser
 *   indent               indent the output, as slaxproc's "--indent"
 *   method <name>        output method, in place of the stylesheet's
 *   buf                  write the output to a memory stream, and
 *                        print its bytes after the parse
 *   also <name>          a second output (fan-out), in method <name>,
 *                        to a memory stream printed after the parse
 *
 * A test-only output method, "count", writes the number of each kind
 * of event when the output finishes.
 *   highwater            report the store's high-water mark on stderr
 *   store                no output destination (PIN_PF_STORE): the
 *                        store is the result; write it as XML after
 *                        the parse
 *   db <file>            override mmap backing file (default: one per run)
 *   base <path>          the stylesheet's base URI, for document(), in
 *                        place of its file name
 *   step                 act on "pin08-step" PIs in the output, as the
 *                        "step" method below does
 *
 * A test-only output method, "step", changes files in the middle of a
 * run, between input items.  Each <?pin08-step op args?> it sees does
 * one of these, when it's output, and logs it on stderr:
 *   write <path> <text>  replace <path> with <text> and a newline
 *   rename <from> <to>   rename <from> over <to>
 *   remove <path>        remove <path>
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <unistd.h>
#include <string.h>
#include <err.h>
#include <sys/types.h>
#include <limits.h>

#include <libxml/parser.h>
#include <libxml/tree.h>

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
#include <libpin/pin_output_select.h>
#include <libnus/nus_output_stream.h>
#include <libnus/nus_output_method.h>
#include "pin_test.h"


/*
 * The "count" method: counts each kind of event, and writes the
 * counts at finish.  It covers nus_output_method_register().
 */
typedef enum {
    P8C_START, P8C_OPEN, P8C_NS, P8C_ATTRIB, P8C_ATTRIB_RAW,
    P8C_END_ATTRIBS, P8C_TEXT, P8C_COMMENT, P8C_PI, P8C_CLOSE,
    P8C_MAX
} pin08_count_kind_t;

static const char *pin08_count_names[P8C_MAX] = {
    "start", "open", "ns", "attrib", "attrib_raw",
    "end_attribs", "text", "comment", "pi", "close",
};

typedef struct {
    nus_output_stream_t p8c_stream; /* Where the counts go (not ours) */
    unsigned p8c_count[P8C_MAX]; /* Events seen, by kind */
} pin08_count_t;

#define PIN08_COUNT(_opaque, _kind)					\
    do {								\
	pin08_count_t *_cp = (_opaque);					\
	_cp->p8c_count[_kind] += 1;					\
	return 0;							\
    } while (0)

static int
pin08_count_start (NUS_OUTPUT_START_ARGS)
{
    PIN08_COUNT(opaque, P8C_START);
}

static int
pin08_count_open (NUS_OUTPUT_OPEN_ARGS)
{
    PIN08_COUNT(opaque, P8C_OPEN);
}

static int
pin08_count_ns (NUS_OUTPUT_NS_ARGS)
{
    PIN08_COUNT(opaque, P8C_NS);
}

static int
pin08_count_attrib (NUS_OUTPUT_ATTRIB_ARGS)
{
    PIN08_COUNT(opaque, P8C_ATTRIB);
}

static int
pin08_count_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    PIN08_COUNT(opaque, P8C_ATTRIB_RAW);
}

static int
pin08_count_end_attribs (NUS_OUTPUT_END_ATTRIBS_ARGS)
{
    PIN08_COUNT(opaque, P8C_END_ATTRIBS);
}

static int
pin08_count_text (NUS_OUTPUT_TEXT_ARGS)
{
    PIN08_COUNT(opaque, P8C_TEXT);
}

static int
pin08_count_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    PIN08_COUNT(opaque, P8C_COMMENT);
}

static int
pin08_count_pi (NUS_OUTPUT_PI_ARGS)
{
    PIN08_COUNT(opaque, P8C_PI);
}

static int
pin08_count_close (NUS_OUTPUT_CLOSE_ARGS)
{
    PIN08_COUNT(opaque, P8C_CLOSE);
}

static int
pin08_count_finish (NUS_OUTPUT_FINISH_ARGS)
{
    pin08_count_t *cp = opaque;

    for (int i = 0; i < P8C_MAX; i++)
	if (nus_output_stream_printf(&cp->p8c_stream, "count: %s %u\n",
				     pin08_count_names[i],
				     cp->p8c_count[i]) < 0)
	    return -1;

    return nus_output_stream_flush(&cp->p8c_stream);
}

static void
pin08_count_free (NUS_OUTPUT_FREE_ARGS)
{
    free(opaque);
}

static const nus_output_funcs_t pin08_count_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "count",
    .nof_start       = pin08_count_start,
    .nof_open        = pin08_count_open,
    .nof_ns          = pin08_count_ns,
    .nof_attrib      = pin08_count_attrib,
    .nof_attrib_raw  = pin08_count_attrib_raw,
    .nof_end_attribs = pin08_count_end_attribs,
    .nof_text        = pin08_count_text,
    .nof_comment     = pin08_count_comment,
    .nof_pi          = pin08_count_pi,
    .nof_close       = pin08_count_close,
    .nof_finish      = pin08_count_finish,
    .nof_error       = nus_output_error_stderr,
    .nof_free        = pin08_count_free,
};

static int
pin08_count_init (nus_output_t *sinkp, const nus_output_method_args_t *argsp)
{
    pin08_count_t *cp = calloc(1, sizeof(*cp));
    if (cp == NULL)
	return -1;

    cp->p8c_stream = *argsp->noma_streamp;
    sinkp->no_funcs = &pin08_count_funcs;
    sinkp->no_opaque = cp;
    return 0;
}

static const nus_output_method_t pin08_count_method = {
    .nom_version = NUS_OUTPUT_METHOD_VERSION,
    .nom_name = "count",
    .nom_init = pin08_count_init,
};

/* Print the bytes of a memory stream, then free it */
/*
 * The "step" method: one file operation per "pin08-step" PI, done as
 * the PI is output, so a stylesheet can change a file that document()
 * reads between two items of a streamed input.
 */
#define PIN08_STEP_TARGET "pin08-step"

typedef struct {
    nus_output_stream_t p8s_stream; /* Where the log goes (not ours) */
} pin08_step_t;

/* Split off the next space-separated word; returns NULL if none */
static char *
pin08_step_word (char **cpp)
{
    char *cp = *cpp + strspn(*cpp, " \t\n");
    if (*cp == '\0')
	return NULL;

    char *ep = cp + strcspn(cp, " \t\n");
    if (*ep != '\0') {
	*ep = '\0';
	ep += 1;
    }
    *cpp = ep;
    return cp;
}

static int
pin08_step_write (const char *path, const char *text)
{
    FILE *fp = fopen(path, "w");
    if (fp == NULL)
	return -1;

    int rc = fprintf(fp, "%s\n", text);
    if (fclose(fp) != 0)
	rc = -1;
    return (rc < 0) ? -1 : 0;
}

static int
pin08_step_pi (NUS_OUTPUT_PI_ARGS)
{
    pin08_step_t *sp = opaque;

    if (strcmp(target, PIN08_STEP_TARGET) != 0)
	return 0;

    char *copy = strdup(data ?: "");
    if (copy == NULL)
	return -1;

    char *rest = copy;
    char *op = pin08_step_word(&rest);
    char *a1 = pin08_step_word(&rest);
    int rc = -1;

    if (op == NULL || a1 == NULL) {
	/* Bad step; reported below */
    } else if (strcmp(op, "write") == 0) {
	rc = pin08_step_write(a1, rest + strspn(rest, " \t\n"));
    } else if (strcmp(op, "rename") == 0) {
	char *a2 = pin08_step_word(&rest);
	if (a2 != NULL)
	    rc = rename(a1, a2);
    } else if (strcmp(op, "remove") == 0) {
	rc = unlink(a1);
    }

    if (rc < 0)
	nus_output_stream_printf(&sp->p8s_stream, "step: failed: %s\n",
				 data ?: "");
    else
	nus_output_stream_printf(&sp->p8s_stream, "step: %s %s\n", op, a1);
    nus_output_stream_flush(&sp->p8s_stream);

    free(copy);
    return 0;
}

static void
pin08_step_free (NUS_OUTPUT_FREE_ARGS)
{
    free(opaque);
}

static const nus_output_funcs_t pin08_step_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "step",
    .nof_pi          = pin08_step_pi,
    .nof_error       = nus_output_error_stderr,
    .nof_free        = pin08_step_free,
};

static int
pin08_step_init (nus_output_t *sinkp, const nus_output_method_args_t *argsp)
{
    pin08_step_t *sp = calloc(1, sizeof(*sp));
    if (sp == NULL)
	return -1;

    sp->p8s_stream = *argsp->noma_streamp;
    sinkp->no_funcs = &pin08_step_funcs;
    sinkp->no_opaque = sp;
    return 0;
}

static const nus_output_method_t pin08_step_method = {
    .nom_version = NUS_OUTPUT_METHOD_VERSION,
    .nom_name = "step",
    .nom_init = pin08_step_init,
};

static void
pin08_print_buf (nus_output_stream_t *streamp)
{
    size_t len = 0;
    const char *data = nus_output_stream_buf_data(streamp, &len);

    if (data)
	fwrite(data, 1, len, stdout);
    nus_output_stream_free(streamp);
}

static const char *
check_arg (const char *arg, const char *name)
{
    if (arg == NULL)
	errx(1, "missing argument for '%s'", name);
    return arg;
}

typedef struct {
    int total;
} pin08_modes_ctx_t;

static void
pin08_mode_cb (void *opaque, const char *mode, int count)
{
    pin08_modes_ctx_t *ctx = opaque;
    ctx->total++;
    printf("mode: %s (%d pattern%s)\n",
	   mode ?: "(default)", count, count == 1 ? "" : "s");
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
    int opt_modes = 0;
    int opt_passthru = 1;
    int opt_highwater = 0;
    int opt_fraghigh = 0;
    int opt_errcount = 0;
    int opt_rtfs = 0;
    int opt_once = 0;
    int opt_store = 0;
    unsigned opt_out_flags = 0;
    unsigned opt_width = 0;
    const char *opt_method = NULL;
    const char *opt_also = NULL;
    int opt_buf = 0;
    int opt_step = 0;
    const char *opt_base = NULL;

    /* Collected param name=value overrides */
    char *opt_param_names[64];
    const char *opt_param_values[64];
    int opt_param_count = 0;

    argc = xo_parse_args(argc, argv);
    if (argc < 0)
	xo_err(1, "pin_08: argument issue");

    for (int i = 1; argv[i]; i++) {
	const char *cp = argv[i];

	if (strcmp(cp, "input") == 0 || strcmp(cp, "file") == 0) {
	    opt_xslt = check_arg(argv[++i], "xslt filename");
	} else if (strcmp(cp, "xml") == 0) {
	    opt_xml = check_arg(argv[++i], "xml filename");
	} else if (strcmp(cp, "modes") == 0) {
	    opt_modes = 1;
	} else if (strcmp(cp, "action") == 0) {
	    const char *a = check_arg(argv[++i], "action");
	    if (strcmp(a, "save") == 0)
		opt_action = PIA_SAVE;
	    else if (strcmp(a, "save-simple") == 0)
		opt_action = PIA_SAVE_ATSTR;
	    else
		opt_action = PIA_DISCARD;
	} else if (strcmp(cp, "dump") == 0) {
	    opt_dump = 1;
	} else if (strcmp(cp, "quiet") == 0) {
	    opt_quiet = 1;
	} else if (strcmp(cp, "clean") == 0) {
	    opt_clean = 1;
	} else if (strcmp(cp, "debug") == 0) {
	    opt_debug = 1;
	} else if (strcmp(cp, "indent") == 0) {
	    opt_out_flags |= PIN_OUTPUT_SELECT_F_INDENT;
	} else if (strcmp(cp, "width") == 0) {
	    opt_width = atoi(check_arg(argv[++i], "indent width"));
	} else if (strcmp(cp, "method") == 0) {
	    opt_method = check_arg(argv[++i], "method name");
	} else if (strcmp(cp, "also") == 0) {
	    opt_also = check_arg(argv[++i], "method name");
	} else if (strcmp(cp, "buf") == 0) {
	    opt_buf = 1;
	} else if (strcmp(cp, "highwater") == 0) {
	    opt_highwater = 1;
	} else if (strcmp(cp, "fraghigh") == 0) {
	    opt_fraghigh = 1;
	} else if (strcmp(cp, "errcount") == 0) {
	    opt_errcount = 1;
	} else if (strcmp(cp, "rtfs") == 0) {
	    opt_rtfs = 1;
	} else if (strcmp(cp, "once") == 0) {
	    opt_once = 1;
	} else if (strcmp(cp, "store") == 0) {
	    opt_store = 1;
	} else if (strcmp(cp, "passthru") == 0) {
	    opt_passthru = 1;
	} else if (strcmp(cp, "nopassthru") == 0) {
	    opt_passthru = 0;
	} else if (strcmp(cp, "db") == 0) {
	    opt_db = check_arg(argv[++i], "db filename");
	} else if (strcmp(cp, "base") == 0) {
	    opt_base = check_arg(argv[++i], "base path");
	} else if (strcmp(cp, "step") == 0) {
	    opt_step = 1;
	} else if (strcmp(cp, "param") == 0) {
	    const char *nv = check_arg(argv[++i], "param name=value");
	    const char *eq = strchr(nv, '=');
	    if (eq == NULL)
		errx(1, "param argument must be name=value, got '%s'", nv);
	    if (opt_param_count >= (int)(sizeof(opt_param_names) / sizeof(*opt_param_names)))
		errx(1, "too many param arguments");
	    char *namebuf = strndup(nv, (size_t)(eq - nv));
	    if (namebuf == NULL)
		err(1, "strndup");
	    opt_param_names[opt_param_count] = namebuf;
	    opt_param_values[opt_param_count] = eq + 1;
	    opt_param_count += 1;
	}
    }

    if (opt_xslt == NULL)
	errx(1, "missing required 'input' argument");

    if (nus_output_method_register(&pin08_count_method) < 0)
	errx(1, "nus_output_method_register failed");
    if (nus_output_method_register(&pin08_step_method) < 0)
	errx(1, "nus_output_method_register failed for 'step'");

    if (!opt_quiet)
	psu_log_enable(1);

    if (opt_db == NULL)
        opt_db = pin_test_tmp_file("pin08", "sxb");

    if (opt_clean)
	unlink(opt_db);

    xmlDocPtr docp = xmlReadFile(opt_xslt, NULL, 0);
    if (docp == NULL)
	errx(1, "xmlReadFile failed for '%s'", opt_xslt);

    if (opt_base) {
	xmlFree((xmlChar *) docp->URL);
	docp->URL = xmlStrdup((const xmlChar *) opt_base);
    }

    if (opt_modes) {
	pin08_modes_ctx_t ctx = { 0 };
	int n = pin_for_each_mode(docp, pin08_mode_cb, &ctx);
	printf("total: %d mode%s\n", n, n == 1 ? "" : "s");
	xmlFreeDoc(docp);
	return 0;
    }

    if (opt_xml == NULL)
	errx(1, "missing required 'xml' argument");

    /*
     * Resolve a bare xml filename (no slashes) relative to the XSLT file's
     * directory, so tests can name their XML file without a path and have it
     * found alongside the stylesheet.  Paths that already contain a '/' --
     * whether absolute or relative-to-cwd -- are used unchanged.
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

    pa_mmap_t *pmp = pa_mmap_open(opt_db, "pin08", 0, 0644);
    if (pmp == NULL)
	errx(1, "%s: pa_mmap_open failed", opt_db);

    nus_workspace_t *workp = nus_workspace_open(pmp, "pin08");
    if (workp == NULL)
	errx(1, "%s: nus_workspace_open failed", opt_db);

    xo_filter_t *xfp = pin_filter_create(NULL, workp);
    pin_rulebook_t *rb = pin_rulebook_setup(workp, NULL, "pin08");

    /* "rtfs" restores the refusal to step into a fragment */
    pin_rulebook_set_rtfs(rb, opt_rtfs);

    /* "once" builds a global when its container closes */
    pin_rulebook_set_globals_once(rb, opt_once);

    int count = pin_compile(docp, xfp, rb, opt_action, 0);
    xmlFreeDoc(docp);

    if (count < 0)
	errx(1, "pin_compile failed");

    printf("compiled %d pattern%s\n", count, count == 1 ? "" : "s");

    pin_parse_t *parsep = pin_parse_open(pmp, workp, "pin08", opt_xml, 0);
    if (parsep == NULL)
	errx(1, "%s: pin_parse_open failed", opt_xml);

    if (opt_debug)
	pin_parse_flags_set(parsep, PIN_PF_DEBUG);
    if (opt_store)
	pin_parse_flags_set(parsep, PIN_PF_STORE);

    pin_parse_passthru(parsep, opt_passthru);
    pin_parse_set_filter(parsep, xfp);
    pin_parse_set_rulebook(parsep, rb);

    for (int i = 0; i < opt_param_count; i++)
	pin_parse_set_param(parsep, opt_param_names[i], opt_param_values[i]);

    if (opt_width)
	pin_parse_set_indent_width(parsep, opt_width);

    /*
     * Output is written as it is made, in the stylesheet's method
     * (or "method"), to stdout (or, with "buf", to memory).  "also"
     * adds a second output, to memory.
     */
    nus_output_stream_t stream, also_stream, step_stream;
    if (opt_dump && !opt_store) {
	int rc = opt_buf ? nus_output_stream_buf_init(&stream)
	    : nus_output_stream_file_init(&stream, stdout);
	if (rc < 0 || pin_parse_add_output_method(parsep, opt_method, &stream,
						   opt_out_flags) < 0)
	    errx(1, "pin_parse_add_output_method failed");

	if (opt_also && (nus_output_stream_buf_init(&also_stream) < 0
		|| pin_parse_add_output_method(parsep, opt_also, &also_stream,
					       opt_out_flags) < 0))
	    errx(1, "pin_parse_add_output_method failed for 'also'");

	if (opt_step && (nus_output_stream_file_init(&step_stream, stderr) < 0
		|| pin_parse_add_output_method(parsep, "step", &step_stream,
					       0) < 0))
	    errx(1, "pin_parse_add_output_method failed for 'step'");
    }

    pin_parse(parsep);

    if (opt_store)
	pin_parse_emit_xml(parsep, stdout);

    if (opt_highwater)
	fprintf(stderr, "store high-water mark: %u nodes\n",
		pin_parse_store_high_water(parsep));
    if (opt_fraghigh)
	fprintf(stderr, "fragment high-water mark: %u\n",
		pin_parse_frag_high_water(parsep));
    if (opt_errcount)
	fprintf(stderr, "run-time errors: %u\n",
		pin_parse_error_count(parsep));

    pin_parse_destroy(parsep);

    /* The sinks are gone, so the memory streams can be read and freed */
    if (opt_dump && !opt_store && opt_buf) {
	printf("--- buf ---\n");
	pin08_print_buf(&stream);
    }
    if (opt_dump && !opt_store && opt_also) {
	printf("--- also %s ---\n", opt_also);
	pin08_print_buf(&also_stream);
    }
    pin_filter_destroy(xfp);
    pin_rulebook_close(rb);
    nus_workspace_close(workp);
    pa_mmap_close(pmp);

    for (int i = 0; i < opt_param_count; i++)
	free(opt_param_names[i]);

    return 0;
}
