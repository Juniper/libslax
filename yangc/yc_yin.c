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
 * YIN input (RFC 7950 section 13) into the statement tree, and
 * output of a statement tree as YANG or YIN.
 */

#include <stdlib.h>
#include <string.h>
#include <libxml/parser.h>
#include <libxml/tree.h>
#include <libxml/xmlerror.h>

#include "slaxconfig.h"
#include "yc_int.h"

#define YC_YIN_NS "urn:ietf:params:xml:ns:yang:yin:1"
#define YC_YIN_MAX_DEPTH 200

/*
 * How each keyword maps to XML (RFC 7950 table 13.1): the name of
 * the argument, and whether it is a child element instead of an
 * attribute.
 */
typedef struct yc_yin_arg_s {
    const char *yya_keyword;
    const char *yya_arg;	/* NULL: no argument */
    int yya_element;		/* Argument is a child element */
} yc_yin_arg_t;

static const yc_yin_arg_t yc_yin_args[] = {
    { "action", "name", 0 },
    { "anydata", "name", 0 },
    { "anyxml", "name", 0 },
    { "argument", "name", 0 },
    { "augment", "target-node", 0 },
    { "base", "name", 0 },
    { "belongs-to", "module", 0 },
    { "bit", "name", 0 },
    { "case", "name", 0 },
    { "choice", "name", 0 },
    { "config", "value", 0 },
    { "contact", "text", 1 },
    { "container", "name", 0 },
    { "default", "value", 0 },
    { "description", "text", 1 },
    { "deviate", "value", 0 },
    { "deviation", "target-node", 0 },
    { "enum", "name", 0 },
    { "error-app-tag", "value", 0 },
    { "error-message", "value", 1 },
    { "extension", "name", 0 },
    { "feature", "name", 0 },
    { "fraction-digits", "value", 0 },
    { "grouping", "name", 0 },
    { "identity", "name", 0 },
    { "if-feature", "name", 0 },
    { "import", "module", 0 },
    { "include", "module", 0 },
    { "input", NULL, 0 },
    { "key", "value", 0 },
    { "leaf", "name", 0 },
    { "leaf-list", "name", 0 },
    { "length", "value", 0 },
    { "list", "name", 0 },
    { "mandatory", "value", 0 },
    { "max-elements", "value", 0 },
    { "min-elements", "value", 0 },
    { "modifier", "value", 0 },
    { "module", "name", 0 },
    { "must", "condition", 0 },
    { "namespace", "uri", 0 },
    { "notification", "name", 0 },
    { "ordered-by", "value", 0 },
    { "organization", "text", 1 },
    { "output", NULL, 0 },
    { "path", "value", 0 },
    { "pattern", "value", 0 },
    { "position", "value", 0 },
    { "prefix", "value", 0 },
    { "presence", "value", 0 },
    { "range", "value", 0 },
    { "reference", "text", 1 },
    { "refine", "target-node", 0 },
    { "require-instance", "value", 0 },
    { "revision", "date", 0 },
    { "revision-date", "date", 0 },
    { "rpc", "name", 0 },
    { "status", "value", 0 },
    { "submodule", "name", 0 },
    { "type", "name", 0 },
    { "typedef", "name", 0 },
    { "unique", "tag", 0 },
    { "units", "name", 0 },
    { "uses", "name", 0 },
    { "value", "value", 0 },
    { "when", "condition", 0 },
    { "yang-version", "value", 0 },
    { "yin-element", "value", 0 },
    { NULL, NULL, 0 }
};

static const yc_yin_arg_t *
yc_yin_arg_find (const char *keyword)
{
    const yc_yin_arg_t *yyap;

    for (yyap = yc_yin_args; yyap->yya_keyword; yyap++)
        if (strcmp(yyap->yya_keyword, keyword) == 0)
            return yyap;

    return NULL;
}

/*
 * Reading
 */
typedef struct yc_yin_read_s {
    yc_db_t *yyr_db;
    yc_diag_t *yyr_diag;
    uint16_t yyr_file;
    int yyr_failed;
} yc_yin_read_t;

static void
yc_yin_error (yc_yin_read_t *yyrp, xmlNodePtr node, const char *fmt, ...)
{
    va_list vap;
    char *msg = NULL;

    va_start(vap, fmt);
    if (vasprintf(&msg, fmt, vap) < 0)
        msg = NULL;
    va_end(vap);
    if (msg == NULL)
        return;

    yc_diag_add(yyrp->yyr_diag, YC_DIAG_ERROR,
                node ? (unsigned) xmlGetLineNo(node) : 0, 0, "%s", msg);
    free(msg);
}

static int
yc_yin_is_yin (const xmlNode *node)
{
    return node->ns && node->ns->href
        && strcmp((const char *) node->ns->href, YC_YIN_NS) == 0;
}

static int
yc_yin_is_blank (const xmlChar *cp)
{
    for (; cp && *cp; cp++)
        if (*cp != ' ' && *cp != '\t' && *cp != '\n' && *cp != '\r')
            return 0;
    return 1;
}

/* Return TRUE if an element has text but no child elements */
static int
yc_yin_is_text_only (xmlNodePtr node)
{
    xmlNodePtr child;

    if (node->properties)
        return FALSE;

    for (child = node->children; child; child = child->next)
        if (child->type == XML_ELEMENT_NODE)
            return FALSE;

    return node->children != NULL;
}

/* Make a statement, with its keyword and argument */
static yc_stmt_id_t
yc_yin_stmt (yc_yin_read_t *yyrp, xmlNodePtr node, const char *keyword,
             const char *arg, int ext, yc_stmt_id_t parent)
{
    yc_db_t *dbp = yyrp->yyr_db;
    yc_stmt_id_t id;
    yc_stmt_t *ysp = yc_stmt_alloc(dbp, &id);
    nus_name_id_t kid = nus_namepool_atom(dbp->yd_work, keyword, TRUE);

    if (ysp == NULL || nus_name_id_is_null(kid)) {
        yc_yin_error(yyrp, node, "out of memory");
        yyrp->yyr_failed = TRUE;
        return yc_stmt_id_null_atom();
    }

    ysp->ys_kw = YC_KW_NONE;
    ysp->ys_flags = ext ? YSF_EXT : 0;
    ysp->ys_spare = 0;
    ysp->ys_keyword = kid;
    ysp->ys_arg = pa_arb_null_atom();
    ysp->ys_parent = parent;
    ysp->ys_child = yc_stmt_id_null_atom();
    ysp->ys_next = yc_stmt_id_null_atom();
    ysp->ys_loc.nsl_file = yyrp->yyr_file;
    ysp->ys_loc.nsl_line = xmlGetLineNo(node);
    ysp->ys_loc.nsl_col = 1;

    if (arg) {
        pa_arb_atom_t aid = pa_arb_alloc_string(dbp->yd_work->nw_textpool,
                                                arg);
        if (pa_arb_is_null(aid)) {
            yyrp->yyr_failed = TRUE;
            return id;
        }
        yc_stmt_addr(dbp, id)->ys_arg = aid;
    }

    return id;
}

static yc_stmt_id_t
yc_yin_convert (yc_yin_read_t *yyrp, xmlNodePtr node, yc_stmt_id_t parent,
                unsigned depth)
{
    yc_db_t *dbp = yyrp->yyr_db;
    const char *name = (const char *) node->name;
    const yc_yin_arg_t *yyap = NULL;
    char *keyword = NULL;
    xmlChar *argtext = NULL;
    const char *arg = NULL;
    xmlNodePtr argnode = NULL;
    xmlAttrPtr attr;
    xmlNodePtr child;
    int ext = FALSE;
    yc_stmt_id_t id = yc_stmt_id_null_atom();
    yc_stmt_id_t last = yc_stmt_id_null_atom();

    if (depth > YC_YIN_MAX_DEPTH) {
        yc_yin_error(yyrp, node, "statements nested too deeply");
        return id;
    }

    if (yc_yin_is_yin(node)) {
        yyap = yc_yin_arg_find(name);
        if (yyap == NULL) {
            yc_yin_error(yyrp, node, "'%s' is not a YANG statement", name);
            return id;
        }
        keyword = strdup(name);
    } else {
        /* An extension: "prefix:name" from the element's prefix */
        if (node->ns == NULL || node->ns->prefix == NULL) {
            yc_yin_error(yyrp, node, "extension element '%s' needs a "
                         "namespace prefix", name);
            return id;
        }

        ext = TRUE;
        if (asprintf(&keyword, "%s:%s", (const char *) node->ns->prefix,
                     name) < 0)
            keyword = NULL;
    }

    if (keyword == NULL) {
        yyrp->yyr_failed = TRUE;
        return id;
    }

    /* The argument: an attribute... */
    if (yyap && yyap->yya_arg && !yyap->yya_element) {
        for (attr = node->properties; attr; attr = attr->next) {
            if (attr->ns == NULL
                    && strcmp((const char *) attr->name, yyap->yya_arg) == 0) {
                argtext = xmlNodeGetContent((xmlNodePtr) attr);
                break;
            }
        }

        if (argtext == NULL)
            yc_yin_error(yyrp, node, "'%s' needs a '%s' attribute", name,
                         yyap->yya_arg);
    } else if (ext) {
        /* An extension's argument form is not known here; take a
         * sole attribute.  An element form stays as substatements. */
        for (attr = node->properties; attr; attr = attr->next) {
            if (attr->ns == NULL) {
                argtext = xmlNodeGetContent((xmlNodePtr) attr);
                break;
            }
        }
    }

    /*
     * An extension argument that is an element (yin-element true) is
     * recognised as a first child, in the extension's namespace, that
     * holds only text.  This guesses wrong for an extension without
     * an argument whose first substatement looks the same.
     */
    if (ext && argtext == NULL) {
        child = node->children;
        while (child && child->type != XML_ELEMENT_NODE)
            child = child->next;

        if (child && child->ns == node->ns && yc_yin_is_text_only(child)) {
            argnode = child;
            argtext = xmlNodeGetContent(child);
        }
    }

    /* Attributes that do not belong */
    for (attr = node->properties; attr; attr = attr->next) {
        if (attr->ns != NULL)
            continue;
        if (yyap && yyap->yya_arg && !yyap->yya_element
                && strcmp((const char *) attr->name, yyap->yya_arg) == 0)
            continue;
        if (ext && argtext != NULL)
            continue;
        yc_yin_error(yyrp, node, "'%s' has an unexpected attribute '%s'",
                     name, (const char *) attr->name);
    }

    /* ...or a child element */
    if (yyap && yyap->yya_arg && yyap->yya_element) {
        for (child = node->children; child; child = child->next) {
            if (child->type == XML_ELEMENT_NODE && yc_yin_is_yin(child)
                    && strcmp((const char *) child->name,
                              yyap->yya_arg) == 0) {
                argnode = child;
                argtext = xmlNodeGetContent(child);
                break;
            }
        }

        if (argnode == NULL)
            yc_yin_error(yyrp, node, "'%s' needs a '%s' element", name,
                         yyap->yya_arg);
    }

    arg = (const char *) argtext;
    id = yc_yin_stmt(yyrp, node, keyword, arg, ext, parent);
    free(keyword);
    if (argtext)
        xmlFree(argtext);
    if (yc_stmt_id_is_null(id))
        return id;

    for (child = node->children; child; child = child->next) {
        if (child->type == XML_TEXT_NODE || child->type == XML_CDATA_SECTION_NODE) {
            if (!yc_yin_is_blank(child->content))
                yc_yin_error(yyrp, node, "'%s' cannot contain text", name);
            continue;
        }

        if (child->type != XML_ELEMENT_NODE || child == argnode)
            continue;

        yc_stmt_id_t cid = yc_yin_convert(yyrp, child, id, depth + 1);
        if (yc_stmt_id_is_null(cid))
            continue;

        if (yc_stmt_id_is_null(last))
            yc_stmt_addr(dbp, id)->ys_child = cid;
        else
            yc_stmt_addr(dbp, last)->ys_next = cid;
        last = cid;
    }

    return id;
}

static void
yc_yin_xml_error (void *ctx, const xmlError *err)
{
    yc_diag_t *ydgp = ctx;
    char *msg = err->message ? strdup(err->message) : NULL;

    if (msg) {
        size_t len = strlen(msg);
        while (len > 0 && (msg[len - 1] == '\n' || msg[len - 1] == '\r'))
            msg[--len] = '\0';
    }

    yc_diag_add_id(ydgp, err->level == XML_ERR_WARNING
                   ? YC_DIAG_WARNING : YC_DIAG_ERROR, YC_MSG_XML,
                err->line > 0 ? err->line : 0, 0, "%s",
                msg ?: "XML error");
    free(msg);
}

/*
 * Read a YIN file into a statement tree.  The root statement is
 * returned, or null if the file could not be used.
 */
yc_stmt_id_t
yc_yin_parse_file (yc_db_t *dbp, const char *path, yc_diag_t *ydgp)
{
    yc_yin_read_t yyr;
    yc_stmt_id_t root = yc_stmt_id_null_atom();
    xmlParserCtxtPtr ctxt = xmlNewParserCtxt();
    xmlDocPtr doc;
    xmlNodePtr top;

    if (ctxt == NULL) {
        yc_diag_add(ydgp, YC_DIAG_ERROR, 0, 0, "out of memory");
        return root;
    }

    xmlCtxtSetErrorHandler(ctxt, yc_yin_xml_error, ydgp);
    doc = xmlCtxtReadFile(ctxt, path, NULL, XML_PARSE_NONET);
    if (doc == NULL || ydgp->ydg_errors) {
        if (ydgp->ydg_errors == 0)
            yc_diag_add(ydgp, YC_DIAG_ERROR, 0, 0, "cannot read file");
        goto done;
    }

    memset(&yyr, 0, sizeof(yyr));
    yyr.yyr_db = dbp;
    yyr.yyr_diag = ydgp;
    yyr.yyr_file = nus_srcfile_index(nus_srcfile_find(dbp->yd_work, path,
                                                      TRUE));

    top = xmlDocGetRootElement(doc);
    if (top == NULL || !yc_yin_is_yin(top)
            || (strcmp((const char *) top->name, "module") != 0
                && strcmp((const char *) top->name, "submodule") != 0)) {
        yc_yin_error(&yyr, top, "not a YIN module: the root element must "
                     "be a 'module' or 'submodule' in the namespace '%s'",
                     YC_YIN_NS);
        goto done;
    }

    root = yc_yin_convert(&yyr, top, yc_stmt_id_null_atom(), 0);

 done:
    if (doc)
        xmlFreeDoc(doc);
    xmlFreeParserCtxt(ctxt);
    return root;
}

/*
 * Writing
 */
static int
yc_out_is_plain (const char *cp)
{
    if (*cp == '\0')
        return 0;

    for (; *cp; cp++) {
        if (!((*cp >= 'a' && *cp <= 'z') || (*cp >= 'A' && *cp <= 'Z')
              || (*cp >= '0' && *cp <= '9') || *cp == '_' || *cp == '-'
              || *cp == '.' || *cp == ':'))
            return 0;
    }

    return 1;
}

static void
yc_yang_string (FILE *fp, const char *cp)
{
    if (yc_out_is_plain(cp)) {
        fputs(cp, fp);
        return;
    }

    fputc('"', fp);
    for (; *cp; cp++) {
        switch (*cp) {
        case '"':
            fputs("\\\"", fp);
            break;
        case '\\':
            fputs("\\\\", fp);
            break;
        case '\n':
            fputs("\\n", fp);
            break;
        case '\t':
            fputs("\\t", fp);
            break;
        default:
            fputc(*cp, fp);
            break;
        }
    }
    fputc('"', fp);
}

static void
yc_yang_level (yc_db_t *dbp, yc_stmt_id_t id, FILE *fp, int level)
{
    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *arg = yc_stmt_arg(dbp, ysp);

        fprintf(fp, "%*s%s", level * 2, "", yc_stmt_keyword(dbp, ysp));
        if (arg) {
            fputc(' ', fp);
            yc_yang_string(fp, arg);
        }

        if (yc_stmt_id_is_null(ysp->ys_child)) {
            fputs(";\n", fp);
            continue;
        }

        fputs(" {\n", fp);
        yc_yang_level(dbp, ysp->ys_child, fp, level + 1);
        fprintf(fp, "%*s}\n", level * 2, "");
    }
}

/* Write a module or submodule as YANG, with 2-space indentation */
void
yc_yang_write (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp)
{
    yc_yang_level(dbp, root, fp, 0);
}

/* Write text with XML escapes */
static void
yc_yin_text (FILE *fp, const char *cp, int attr)
{
    for (; *cp; cp++) {
        switch (*cp) {
        case '&':
            fputs("&amp;", fp);
            break;
        case '<':
            fputs("&lt;", fp);
            break;
        case '>':
            fputs("&gt;", fp);
            break;
        case '"':
            if (attr)
                fputs("&quot;", fp);
            else
                fputc(*cp, fp);
            break;
        case '\n':
            if (attr)
                fputs("&#10;", fp);
            else
                fputc(*cp, fp);
            break;
        case '\t':
            if (attr)
                fputs("&#9;", fp);
            else
                fputc(*cp, fp);
            break;
        case '\r':
            fputs("&#13;", fp);
            break;
        default:
            fputc(*cp, fp);
            break;
        }
    }
}

typedef struct yc_yin_write_s {
    yc_db_t *yyw_db;
    FILE *yyw_fp;
    const yc_yin_ops_t *yyw_ops;
} yc_yin_write_t;

/* Find the prefix of an extension keyword; NULL if it has none */
static char *
yc_yin_prefix_of (const char *keyword)
{
    const char *colon = strchr(keyword, ':');

    return colon ? strndup(keyword, colon - keyword) : NULL;
}

/* Declare the namespace of each extension prefix used under id */
static void
yc_yin_decls (yc_yin_write_t *yywp, yc_stmt_id_t id, char ***seenp,
              unsigned *countp)
{
    yc_db_t *dbp = yywp->yyw_db;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        char *pfx = (ysp->ys_flags & YSF_EXT)
            ? yc_yin_prefix_of(yc_stmt_keyword(dbp, ysp)) : NULL;

        if (pfx) {
            unsigned i;

            for (i = 0; i < *countp; i++)
                if (strcmp((*seenp)[i], pfx) == 0)
                    break;

            if (i < *countp) {
                free(pfx);
            } else {
                char **newp = realloc(*seenp, (*countp + 1) * sizeof(*newp));
                if (newp) {
                    *seenp = newp;
                    newp[(*countp)++] = pfx;
                } else
                    free(pfx);
            }
        }

        yc_yin_decls(yywp, ysp->ys_child, seenp, countp);
    }
}

static void
yc_yin_indent (FILE *fp, int level)
{
    fprintf(fp, "%*s", level * 2, "");
}

static void
yc_yin_level (yc_yin_write_t *yywp, yc_stmt_id_t id, int level, int top)
{
    yc_db_t *dbp = yywp->yyw_db;
    FILE *fp = yywp->yyw_fp;

    for (; !yc_stmt_id_is_null(id); id = yc_stmt_addr(dbp, id)->ys_next) {
        yc_stmt_t *ysp = yc_stmt_addr(dbp, id);
        const char *keyword = yc_stmt_keyword(dbp, ysp);
        const char *arg = yc_stmt_arg(dbp, ysp);
        const char *argname = NULL;
        int element = FALSE;

        if (ysp->ys_flags & YSF_EXT) {
            if (yywp->yyw_ops && yywp->yyw_ops->yyo_ext_arg)
                argname = yywp->yyw_ops->yyo_ext_arg(yywp->yyw_ops->yyo_ctx,
                                                     keyword, &element);
            if (argname == NULL && arg)
                argname = "value";
        } else {
            const yc_yin_arg_t *yyap = yc_yin_arg_find(keyword);

            if (yyap) {
                argname = yyap->yya_arg;
                element = yyap->yya_element;
            }
        }

        yc_yin_indent(fp, level);
        fprintf(fp, "<%s", keyword);

        if (top) {
            char **seen = NULL;
            unsigned count = 0, i;

            fprintf(fp, " %s=\"", argname ?: "name");
            yc_yin_text(fp, arg ?: "", TRUE);
            fputc('"', fp);
            fprintf(fp, "\n");
            yc_yin_indent(fp, level + 1);
            fprintf(fp, "xmlns=\"%s\"", YC_YIN_NS);

            yc_yin_decls(yywp, ysp->ys_child, &seen, &count);
            for (i = 0; i < count; i++) {
                const char *ns = yywp->yyw_ops && yywp->yyw_ops->yyo_prefix_ns
                    ? yywp->yyw_ops->yyo_prefix_ns(yywp->yyw_ops->yyo_ctx,
                                                   seen[i]) : NULL;

                if (ns) {
                    fprintf(fp, "\n");
                    yc_yin_indent(fp, level + 1);
                    fprintf(fp, "xmlns:%s=\"", seen[i]);
                    yc_yin_text(fp, ns, TRUE);
                    fputc('"', fp);
                }
                free(seen[i]);
            }
            free(seen);
        } else if (arg && argname && !element) {
            fprintf(fp, " %s=\"", argname);
            yc_yin_text(fp, arg, TRUE);
            fputc('"', fp);
        }

        int has_elem = (arg && argname && element);

        if (yc_stmt_id_is_null(ysp->ys_child) && !has_elem) {
            fputs(top ? ">\n" : "/>\n", fp);
            if (top)
                fprintf(fp, "</%s>\n", keyword);
            continue;
        }

        fputs(">\n", fp);
        if (has_elem) {
            /* An extension's argument element shares its namespace */
            char *pfx = (ysp->ys_flags & YSF_EXT)
                ? yc_yin_prefix_of(keyword) : NULL;
            const char *sep = pfx ? ":" : "";

            yc_yin_indent(fp, level + 1);
            fprintf(fp, "<%s%s%s>", pfx ?: "", sep, argname);
            yc_yin_text(fp, arg, FALSE);
            fprintf(fp, "</%s%s%s>\n", pfx ?: "", sep, argname);
            free(pfx);
        }

        yc_yin_level(yywp, ysp->ys_child, level + 1, FALSE);
        yc_yin_indent(fp, level);
        fprintf(fp, "</%s>\n", keyword);
    }
}

/* Write a module or submodule as YIN */
void
yc_yin_write (yc_db_t *dbp, yc_stmt_id_t root, FILE *fp,
              const yc_yin_ops_t *opsp)
{
    yc_yin_write_t yyw;

    yyw.yyw_db = dbp;
    yyw.yyw_fp = fp;
    yyw.yyw_ops = opsp;

    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n", fp);
    yc_yin_level(&yyw, root, 0, TRUE);
}
