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
 * Validation errors: recording them and printing them as text, as
 * NETCONF rpc-error elements, or as RFC 8040 JSON.
 */

#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "yc_vint.h"

static const char *yc_etag_names[YC_ETAG_MAX] = {
    "in-use", "invalid-value", "too-big", "missing-attribute",
    "bad-attribute", "unknown-attribute", "missing-element", "bad-element",
    "unknown-element", "unknown-namespace", "access-denied", "lock-denied",
    "resource-denied", "rollback-failed", "data-exists", "data-missing",
    "operation-not-supported", "operation-failed", "malformed-message",
};

static const char *yc_etype_names[] = {
    "application", "rpc", "protocol", "transport",
};

const char *
yc_error_tag_name (int tag)
{
    if (tag < 0 || tag >= YC_ETAG_MAX)
        return "operation-failed";
    return yc_etag_names[tag];
}

static void
yc_ev_cfree (const char *p)
{
    free((void *) (uintptr_t) p);
}

static char *
yc_ev_dup (const char *s)
{
    return s ? strdup(s) : NULL;
}

/* Free the strings of one entry */
static void
yc_ev_free (yc_error_t *ep)
{
    yc_ev_cfree(ep->yer_app_tag);
    yc_ev_cfree(ep->yer_message);
    yc_ev_cfree(ep->yer_path);
    yc_ev_cfree(ep->yer_path_nc);
    yc_ev_cfree(ep->yer_nsdecls);
    for (unsigned i = 0; i < ep->yer_info_count; i++) {
        yc_ev_cfree(ep->yer_info[i].yei_name);
        yc_ev_cfree(ep->yer_info[i].yei_value);
    }
    memset(ep, 0, sizeof(*ep));
}

/* Discard all errors */
void
yc_valid_clear (yc_valid_t *vh)
{
    for (unsigned i = 0; i < vh->yv_error_count; i++)
        yc_ev_free(&vh->yv_errors[i]);
    vh->yv_error_count = 0;
    vh->yv_nerrors = 0;
    vh->yv_nwarnings = 0;
}

void
yc_valid_truncate (yc_valid_t *vh, unsigned count)
{
    if (count >= vh->yv_error_count)
        return;
    for (unsigned i = count; i < vh->yv_error_count; i++) {
        if (vh->yv_errors[i].yer_severity == YC_ES_ERROR)
            vh->yv_nerrors -= 1;
        else
            vh->yv_nwarnings -= 1;
        yc_ev_free(&vh->yv_errors[i]);
    }
    vh->yv_error_count = count;
}

/* True if the limits say that no more should be looked for */
int
yc_verror_stop (yc_valid_t *vh)
{
    if ((vh->yv_flags & YC_VF_FIRST_ERROR) && vh->yv_nerrors)
        return TRUE;
    if (vh->yv_max_errors && vh->yv_nerrors >= vh->yv_max_errors)
        return TRUE;
    return FALSE;
}

static void
yc_ev_info (yc_error_t *ep, const char *name, const char *value)
{
    if (name == NULL || ep->yer_info_count >= YC_ERROR_INFO_MAX)
        return;

    ep->yer_info[ep->yer_info_count].yei_name = yc_ev_dup(name);
    ep->yer_info[ep->yer_info_count].yei_value = yc_ev_dup(value ? value : "");
    ep->yer_info_count += 1;
}

/*
 * Record an error or warning.  Nothing is reported once the limits are
 * reached.  The path comes from the view node, plus the name of a child
 * that is not in the view.
 */
void
yc_vreport (yc_valid_t *vh, const yc_vrep_t *rp, const char *fmt, ...)
{
    yc_error_t *ep;
    va_list vap;
    char buf[1024];

    if (vh->yv_walk.yvw_quiet)
        return;
    if (rp->yvr_severity == YC_ES_ERROR && yc_verror_stop(vh))
        return;

    if (vh->yv_error_count == vh->yv_error_max) {
        unsigned nmax = vh->yv_error_max ? vh->yv_error_max * 2 : 16;
        yc_error_t *np = realloc(vh->yv_errors, nmax * sizeof(*np));

        if (np == NULL)
            return;
        vh->yv_errors = np;
        vh->yv_error_max = nmax;
    }

    ep = &vh->yv_errors[vh->yv_error_count];
    memset(ep, 0, sizeof(*ep));

    va_start(vap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, vap);
    va_end(vap);

    ep->yer_type = rp->yvr_type;
    ep->yer_severity = rp->yvr_severity;
    ep->yer_tag = rp->yvr_tag;
    ep->yer_app_tag = yc_ev_dup(rp->yvr_app_tag);
    ep->yer_message = yc_ev_dup(buf);

    if (rp->yvr_vnode || rp->yvr_name) {
        char *nsdecls = NULL;

        ep->yer_path = yc_view_path(vh, rp->yvr_vnode, rp->yvr_name,
                                    rp->yvr_ns, FALSE, NULL);
        ep->yer_path_nc = yc_view_path(vh, rp->yvr_vnode, rp->yvr_name,
                                       rp->yvr_ns, TRUE,
                                       &nsdecls);
        ep->yer_nsdecls = nsdecls;
    }

    if (rp->yvr_path && ep->yer_path == NULL)
        ep->yer_path = yc_ev_dup(rp->yvr_path);

    ep->yer_dnode = rp->yvr_dnode;
    for (uint32_t vn = rp->yvr_vnode; ep->yer_dnode == NULL && vn;
                vn = vh->yv_nodes[vn].yvn_parent)
        ep->yer_dnode = vh->yv_nodes[vn].yvn_dnode;
    if (ep->yer_dnode && vh->yv_ops->ydo_line)
        ep->yer_line = vh->yv_ops->ydo_line(vh->yv_octx, ep->yer_dnode);

    yc_ev_info(ep, rp->yvr_info_name, rp->yvr_info_value);
    yc_ev_info(ep, rp->yvr_info2_name, rp->yvr_info2_value);

    vh->yv_error_count += 1;
    if (rp->yvr_severity == YC_ES_ERROR)
        vh->yv_nerrors += 1;
    else
        vh->yv_nwarnings += 1;

    if (vh->yv_func)
        vh->yv_func(vh->yv_func_ctx, ep);
}

unsigned
yc_valid_error_count (yc_valid_t *vh)
{
    return vh->yv_error_count;
}

unsigned
yc_valid_warning_count (yc_valid_t *vh)
{
    return vh->yv_nwarnings;
}

const yc_error_t *
yc_valid_error (yc_valid_t *vh, unsigned index)
{
    return index < vh->yv_error_count ? &vh->yv_errors[index] : NULL;
}

/* Print "text" as XML character data */
static void
yc_ev_xml_text (FILE *fp, const char *text)
{
    for ( ; *text; text++)
        switch (*text) {
        case '<': fputs("&lt;", fp); break;
        case '>': fputs("&gt;", fp); break;
        case '&': fputs("&amp;", fp); break;
        default: fputc(*text, fp);
        }
}

/* Print "text" as the inside of a JSON string */
static void
yc_ev_json_text (FILE *fp, const char *text)
{
    for ( ; *text; text++) {
        unsigned char ch = *text;

        switch (ch) {
        case '"': fputs("\\\"", fp); break;
        case '\\': fputs("\\\\", fp); break;
        case '\n': fputs("\\n", fp); break;
        case '\t': fputs("\\t", fp); break;
        case '\r': fputs("\\r", fp); break;
        default:
            if (ch < 0x20)
                fprintf(fp, "\\u%04x", ch);
            else
                fputc(ch, fp);
        }
    }
}

static void
yc_ev_print_text (FILE *fp, const yc_error_t *ep, const char *source)
{
    const char *sev = ep->yer_severity == YC_ES_ERROR ? "error" : "warning";

    if (source && ep->yer_line)
        fprintf(fp, "%s:%u: ", source, ep->yer_line);
    else if (source)
        fprintf(fp, "%s: ", source);

    fprintf(fp, "%s: ", sev);
    if (ep->yer_path && ep->yer_path[0])
        fprintf(fp, "%s: ", ep->yer_path);
    fprintf(fp, "%s [%s", ep->yer_message, yc_error_tag_name(ep->yer_tag));
    if (ep->yer_app_tag)
        fprintf(fp, ", %s", ep->yer_app_tag);
    fputs("]\n", fp);
}

static void
yc_ev_print_xml (FILE *fp, const yc_error_t *ep)
{
    fprintf(fp, "<rpc-error xmlns=\"%s\">\n", YC_NS_NETCONF);
    fprintf(fp, "  <error-type>%s</error-type>\n",
            yc_etype_names[ep->yer_type & 3]);
    fprintf(fp, "  <error-tag>%s</error-tag>\n", yc_error_tag_name(ep->yer_tag));
    fprintf(fp, "  <error-severity>%s</error-severity>\n",
            ep->yer_severity == YC_ES_ERROR ? "error" : "warning");
    if (ep->yer_app_tag) {
        fputs("  <error-app-tag>", fp);
        yc_ev_xml_text(fp, ep->yer_app_tag);
        fputs("</error-app-tag>\n", fp);
    }
    if (ep->yer_path_nc && ep->yer_path_nc[0]) {
        fprintf(fp, "  <error-path%s%s>", ep->yer_nsdecls ? " " : "",
                ep->yer_nsdecls ? ep->yer_nsdecls : "");
        yc_ev_xml_text(fp, ep->yer_path_nc);
        fputs("</error-path>\n", fp);
    }
    fputs("  <error-message>", fp);
    yc_ev_xml_text(fp, ep->yer_message);
    fputs("</error-message>\n", fp);
    if (ep->yer_info_count) {
        fputs("  <error-info>\n", fp);
        for (unsigned i = 0; i < ep->yer_info_count; i++) {
            fprintf(fp, "    <%s>", ep->yer_info[i].yei_name);
            yc_ev_xml_text(fp, ep->yer_info[i].yei_value);
            fprintf(fp, "</%s>\n", ep->yer_info[i].yei_name);
        }
        fputs("  </error-info>\n", fp);
    }
    fputs("</rpc-error>\n", fp);
}

static void
yc_ev_print_json (FILE *fp, const yc_error_t *ep)
{
    fprintf(fp, "      {\n        \"error-type\": \"%s\",\n",
            yc_etype_names[ep->yer_type & 3]);
    fprintf(fp, "        \"error-tag\": \"%s\"", yc_error_tag_name(ep->yer_tag));
    if (ep->yer_app_tag) {
        fputs(",\n        \"error-app-tag\": \"", fp);
        yc_ev_json_text(fp, ep->yer_app_tag);
        fputc('"', fp);
    }
    if (ep->yer_path && ep->yer_path[0]) {
        fputs(",\n        \"error-path\": \"", fp);
        yc_ev_json_text(fp, ep->yer_path);
        fputc('"', fp);
    }
    fputs(",\n        \"error-message\": \"", fp);
    yc_ev_json_text(fp, ep->yer_message);
    fputc('"', fp);
    if (ep->yer_info_count) {
        fputs(",\n        \"error-info\": {", fp);
        for (unsigned i = 0; i < ep->yer_info_count; i++) {
            fprintf(fp, "%s\n          \"%s\": \"", i ? "," : "",
                    ep->yer_info[i].yei_name);
            yc_ev_json_text(fp, ep->yer_info[i].yei_value);
            fputc('"', fp);
        }
        fputs("\n        }", fp);
    }
    fputs("\n      }", fp);
}

/*
 * Print the entries.  Text prints errors and warnings; XML and JSON
 * are for failures, so they print only the errors.
 */
void
yc_valid_print_errors (yc_valid_t *vh, FILE *fp, yc_eformat_t format,
                       const char *source)
{
    unsigned first = TRUE;

    if (format == YC_EF_JSON && vh->yv_nerrors)
        fputs("{\n  \"ietf-restconf:errors\": {\n    \"error\": [\n", fp);

    for (unsigned i = 0; i < vh->yv_error_count; i++) {
        const yc_error_t *ep = &vh->yv_errors[i];

        if (format == YC_EF_TEXT) {
            yc_ev_print_text(fp, ep, source);
            continue;
        }
        if (ep->yer_severity != YC_ES_ERROR)
            continue;
        if (format == YC_EF_XML) {
            yc_ev_print_xml(fp, ep);
        } else {
            if (!first)
                fputs(",\n", fp);
            yc_ev_print_json(fp, ep);
        }
        first = FALSE;
    }

    if (format == YC_EF_JSON && vh->yv_nerrors)
        fputs("\n    ]\n  }\n}\n", fp);
}
