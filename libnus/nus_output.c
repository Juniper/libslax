/*
 * Copyright (c) 2026, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer, November 2026
 *
 * nus_output -- the writer (engine side of a sink), the fan-out sink
 * and the destination stack.  See nus_output.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "slaxconfig.h"
#include <libnus/nus_output.h>

#define NUS_OUTPUT_CALL(_wrp, _fn, _args...)				\
    (((_wrp)->nwr_sink.no_funcs && (_wrp)->nwr_sink.no_funcs->_fn)		\
     ? (_wrp)->nwr_sink.no_funcs->_fn((_wrp)->nwr_sink.no_opaque, ## _args) \
     : 0)

static int nus_output_ns_fixup(nus_output_writer_t *wrp);

/* Record a failure; once failed, a writer stays failed */
static int
nus_output_rc (nus_output_writer_t *wrp, int rc)
{
    if (rc < 0)
	wrp->nwr_failed = 1;
    return rc;
}

void
nus_output_free (nus_output_t *sinkp)
{
    if (sinkp == NULL)
	return;

    if (sinkp->no_funcs && sinkp->no_funcs->nof_free)
	sinkp->no_funcs->nof_free(sinkp->no_opaque);

    sinkp->no_funcs = NULL;
    sinkp->no_opaque = NULL;
}

void
nus_output_writer_init (nus_output_writer_t *wrp, const nus_output_t *sinkp)
{
    memset(wrp, 0, sizeof(*wrp));
    if (sinkp)
	wrp->nwr_sink = *sinkp;
}

void
nus_output_writer_cleanup (nus_output_writer_t *wrp)
{
    free(wrp->nwr_names);
    free(wrp->nwr_offsets);
    free(wrp->nwr_ns);
    free(wrp->nwr_pend);
    free(wrp->nwr_pend_buf);
    memset(wrp, 0, sizeof(*wrp));
}

/* Append 'len' bytes of 'str', and a NUL, to a growing buffer */
static int
nus_output_buf_add (char **bufp, size_t *lenp, size_t *sizep,
		    const char *str, size_t len)
{
    if (*lenp + len + 1 > *sizep) {
	size_t newsize = *sizep ? *sizep * 2 : 256;
	while (newsize < *lenp + len + 1)
	    newsize *= 2;

	char *np = realloc(*bufp, newsize);
	if (np == NULL)
	    return -1;

	*bufp = np;
	*sizep = newsize;
    }

    if (len)
	memcpy(*bufp + *lenp, str, len);
    (*bufp)[*lenp + len] = '\0';
    *lenp += len + 1;

    return 0;
}

/* Append one string (NULL is stored as an empty string) to nwr_names */
static int
nus_output_names_add (nus_output_writer_t *wrp, const char *str)
{
    return nus_output_buf_add(&wrp->nwr_names, &wrp->nwr_names_len,
			      &wrp->nwr_names_size, str,
			      str ? strlen(str) : 0);
}

/* Turn a stored empty string back into NULL */
static const char *
nus_output_names_get (const char *cp)
{
    return (cp && *cp) ? cp : NULL;
}

/*
 * Held strings keep NULL apart from "", since a sink may treat an
 * empty URI (an undeclaration) differently from none.  NULL is stored
 * as NUS_OUTPUT_PEND_NULL, a byte no name or value holds.
 */
#define NUS_OUTPUT_PEND_NULL "\001"

static int
nus_output_pend_str_add (nus_output_writer_t *wrp, const char *str,
			 size_t len)
{
    if (str == NULL) {
	str = NUS_OUTPUT_PEND_NULL;
	len = 1;
    }

    return nus_output_buf_add(&wrp->nwr_pend_buf, &wrp->nwr_pend_len,
			      &wrp->nwr_pend_buf_size, str, len);
}

static const char *
nus_output_pend_str_get (const char *cp)
{
    return strcmp(cp, NUS_OUTPUT_PEND_NULL) == 0 ? NULL : cp;
}

/* The string after 'cp' in a held entry */
static const char *
nus_output_pend_str_next (const char *cp)
{
    return cp + strlen(cp) + 1;
}

/* Make room for a held entry at slot 'at', moving later ones up */
static nus_output_pend_t *
nus_output_pend_insert (nus_output_writer_t *wrp, unsigned at,
			unsigned kind, size_t off)
{
    if (wrp->nwr_pend_count + 1 > wrp->nwr_pend_size) {
	unsigned newsize = wrp->nwr_pend_size ? wrp->nwr_pend_size * 2 : 16;
	nus_output_pend_t *np = realloc(wrp->nwr_pend, newsize * sizeof(*np));
	if (np == NULL)
	    return NULL;

	wrp->nwr_pend = np;
	wrp->nwr_pend_size = newsize;
    }

    memmove(&wrp->nwr_pend[at + 1], &wrp->nwr_pend[at],
	    (wrp->nwr_pend_count - at) * sizeof(*wrp->nwr_pend));
    wrp->nwr_pend_count += 1;

    nus_output_pend_t *pop = &wrp->nwr_pend[at];
    pop->nopd_kind = kind;
    pop->nopd_off = off;
    return pop;
}

static int
nus_output_is_space (int ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

/*
 * The next name="value" pair in raw attribute text, from 'cp': its
 * start, with the name's length in *namelenp and the pair's end in
 * *endp.  NULL at the end of the text, or at anything that isn't a
 * pair.
 */
static const char *
nus_output_raw_pair (const char *cp, size_t *namelenp, const char **endp)
{
    while (nus_output_is_space(*cp))
	cp += 1;

    const char *start = cp;
    while (*cp && *cp != '=' && !nus_output_is_space(*cp))
	cp += 1;

    *namelenp = cp - start;
    if (*namelenp == 0)
	return NULL;

    while (nus_output_is_space(*cp))
	cp += 1;
    if (*cp != '=')
	return NULL;

    cp += 1;
    while (nus_output_is_space(*cp))
	cp += 1;

    int quote = *cp;
    if (quote != '"' && quote != '\'')
	return NULL;

    const char *qp = strchr(cp + 1, quote);
    if (qp == NULL)
	return NULL;

    *endp = qp + 1;
    return start;
}

/* Is "prefix:name" (or "name", with no prefix) the name 'key'? */
static int
nus_output_attrib_is (const char *prefix, const char *name,
		      const char *key, size_t keylen)
{
    size_t nlen = strlen(name);

    if (prefix == NULL || *prefix == '\0')
	return nlen == keylen && memcmp(key, name, nlen) == 0;

    size_t plen = strlen(prefix);
    return plen + 1 + nlen == keylen
	&& memcmp(key, prefix, plen) == 0 && key[plen] == ':'
	&& memcmp(key + plen + 1, name, nlen) == 0;
}

/*
 * The held entry with an attribute named 'key', or -1.  In raw text,
 * the pair's offsets within the text go in *psp and *pep.
 */
static int
nus_output_pend_find (nus_output_writer_t *wrp, const char *key,
		      size_t keylen, size_t *psp, size_t *pep)
{
    for (unsigned i = 0; i < wrp->nwr_pend_count; i++) {
	nus_output_pend_t *pop = &wrp->nwr_pend[i];
	const char *cp = wrp->nwr_pend_buf + pop->nopd_off;

	if (pop->nopd_kind == NUS_OUTPUT_PEND_ATTRIB) {
	    const char *prefix = nus_output_pend_str_get(cp);
	    const char *uri = nus_output_pend_str_next(cp);
	    const char *name = nus_output_pend_str_next(uri);
	    if (nus_output_attrib_is(prefix, name, key, keylen))
		return (int) i;

	} else if (pop->nopd_kind == NUS_OUTPUT_PEND_RAW) {
	    const char *ep;
	    size_t nlen;
	    for (const char *pp = cp;
		 (pp = nus_output_raw_pair(pp, &nlen, &ep)) != NULL; pp = ep) {
		if (nlen == keylen && memcmp(pp, key, nlen) == 0) {
		    *psp = pp - cp;
		    *pep = ep - cp;
		    return (int) i;
		}
	    }
	}
    }

    return -1;
}

/*
 * Hold a new attribute, whose strings are at 'off' in nwr_pend_buf.
 * One already held with the same name is replaced where it stands; if
 * that one is in raw text, the text on either side of it is kept on
 * either side of the new one.
 */
static int
nus_output_pend_place (nus_output_writer_t *wrp, unsigned kind, size_t off,
		       const char *key, size_t keylen)
{
    size_t ps = 0, pe = 0;
    int idx = nus_output_pend_find(wrp, key, keylen, &ps, &pe);

    if (idx < 0)
	return nus_output_pend_insert(wrp, wrp->nwr_pend_count, kind, off)
	    ? 0 : -1;

    unsigned at = (unsigned) idx;
    if (wrp->nwr_pend[at].nopd_kind != NUS_OUTPUT_PEND_RAW) {
	wrp->nwr_pend[at].nopd_kind = kind;
	wrp->nwr_pend[at].nopd_off = off;
	return 0;
    }

    /* The raw text moves when nwr_pend_buf grows, so split a copy */
    char *copy = strdup(wrp->nwr_pend_buf + wrp->nwr_pend[at].nopd_off);
    if (copy == NULL)
	return -1;

    int rc = 0;
    size_t before = ps;
    while (before > 0 && nus_output_is_space(copy[before - 1]))
	before -= 1;

    const char *after = copy + pe;
    while (nus_output_is_space(*after))
	after += 1;

    if (before > 0) {
	wrp->nwr_pend[at].nopd_off = wrp->nwr_pend_len;
	if (nus_output_pend_str_add(wrp, copy, before) < 0
		|| nus_output_pend_insert(wrp, at + 1, kind, off) == NULL)
	    rc = -1;
	at += 1;
    } else {
	wrp->nwr_pend[at].nopd_kind = kind;
	wrp->nwr_pend[at].nopd_off = off;
    }

    if (rc == 0 && *after) {
	size_t aoff = wrp->nwr_pend_len;
	if (nus_output_pend_str_add(wrp, after, strlen(after)) < 0
		|| nus_output_pend_insert(wrp, at + 1, NUS_OUTPUT_PEND_RAW,
					  aoff) == NULL)
	    rc = -1;
    }

    free(copy);
    return rc;
}

/* Send the open element's held declarations and attributes */
static int
nus_output_pend_flush (nus_output_writer_t *wrp)
{
    int rc = 0;

    for (unsigned i = 0; i < wrp->nwr_pend_count; i++) {
	nus_output_pend_t *pop = &wrp->nwr_pend[i];
	const char *cp = wrp->nwr_pend_buf + pop->nopd_off;
	const char *uri, *name, *value;
	int frc = 0;

	switch (pop->nopd_kind) {
	case NUS_OUTPUT_PEND_NS:
	    uri = nus_output_pend_str_next(cp);
	    frc = NUS_OUTPUT_CALL(wrp, nof_ns, nus_output_pend_str_get(cp),
				  nus_output_pend_str_get(uri));
	    break;

	case NUS_OUTPUT_PEND_ATTRIB:
	    uri = nus_output_pend_str_next(cp);
	    name = nus_output_pend_str_next(uri);
	    value = nus_output_pend_str_next(name);
	    frc = NUS_OUTPUT_CALL(wrp, nof_attrib, nus_output_pend_str_get(cp),
				  nus_output_pend_str_get(uri),
				  nus_output_pend_str_get(name),
				  nus_output_pend_str_get(value));
	    break;

	case NUS_OUTPUT_PEND_RAW:
	    frc = NUS_OUTPUT_CALL(wrp, nof_attrib_raw,
				  nus_output_pend_str_get(cp));
	    break;
	}

	if (frc < 0)
	    rc = -1;
    }

    wrp->nwr_pend_count = 0;
    wrp->nwr_pend_len = 0;
    return nus_output_rc(wrp, rc);
}

/* Send the held attributes and end_attribs, if not sent yet */
static int
nus_output_content (nus_output_writer_t *wrp)
{
    if (!wrp->nwr_attribs_open)
	return 0;

    wrp->nwr_attribs_open = 0;

    int rc = 0;
    if (nus_output_ns_fixup(wrp) < 0 || nus_output_pend_flush(wrp) < 0)
	rc = -1;
    if (NUS_OUTPUT_CALL(wrp, nof_end_attribs) < 0)
	rc = -1;

    return nus_output_rc(wrp, rc);
}

int
nus_output_start (nus_output_writer_t *wrp)
{
    return nus_output_rc(wrp, NUS_OUTPUT_CALL(wrp, nof_start));
}

/*
 * Open an element.  "uri" is its namespace: NULL when it isn't known
 * (it takes what is in scope), "" for no namespace.  The fixup
 * declares a known one that isn't in scope, so it's kept apart from
 * NULL here, as the held strings are.  "flags" carries the element's
 * data type (NUS_OUTPUT_TEXT_TYPE), or zero.
 */
int
nus_output_open (nus_output_writer_t *wrp, const char *prefix,
		 const char *uri, const char *name, unsigned flags)
{
    if (nus_output_content(wrp) < 0)
	return -1;

    if (wrp->nwr_depth + 1 > wrp->nwr_offsets_size) {
	unsigned newsize = wrp->nwr_offsets_size ? wrp->nwr_offsets_size * 2 : 32;
	size_t *op = realloc(wrp->nwr_offsets, newsize * sizeof(*op));
	if (op == NULL)
	    return nus_output_rc(wrp, -1);

	wrp->nwr_offsets = op;
	wrp->nwr_offsets_size = newsize;
    }

    size_t start = wrp->nwr_names_len;
    if (nus_output_names_add(wrp, prefix) < 0
	    || nus_output_names_add(wrp, uri ? uri : NUS_OUTPUT_PEND_NULL) < 0
	    || nus_output_names_add(wrp, name) < 0) {
	wrp->nwr_names_len = start;
	return nus_output_rc(wrp, -1);
    }

    wrp->nwr_offsets[wrp->nwr_depth] = start;
    wrp->nwr_depth += 1;
    wrp->nwr_attribs_open = 1;

    return nus_output_rc(wrp, NUS_OUTPUT_CALL(wrp, nof_open,
					      prefix, uri, name, flags));
}

/* Are two URIs the same?  NULL and "" are both no URI */
static int
nus_output_uri_same (const char *a, const char *b)
{
    if (a == NULL)
	a = "";
    if (b == NULL)
	b = "";
    return strcmp(a, b) == 0;
}

/*
 * Declare "prefix" as "uri" on the open element, held at slot 'at'
 * with its attributes.
 */
static int
nus_output_ns_add (nus_output_writer_t *wrp, const char *prefix,
		   const char *uri, unsigned at)
{
    if (wrp->nwr_ns_count + 1 > wrp->nwr_ns_size) {
	unsigned newsize = wrp->nwr_ns_size ? wrp->nwr_ns_size * 2 : 16;
	size_t *np = realloc(wrp->nwr_ns, newsize * sizeof(*np));
	if (np == NULL)
	    return nus_output_rc(wrp, -1);

	wrp->nwr_ns = np;
	wrp->nwr_ns_size = newsize;
    }

    size_t start = wrp->nwr_names_len;
    if (nus_output_names_add(wrp, prefix) < 0
	    || nus_output_names_add(wrp, uri) < 0) {
	wrp->nwr_names_len = start;
	return nus_output_rc(wrp, -1);
    }

    wrp->nwr_ns[wrp->nwr_ns_count] = start;
    wrp->nwr_ns_count += 1;

    /* Held with the attributes, so the sink sees them in order */
    size_t off = wrp->nwr_pend_len;
    if (nus_output_pend_str_add(wrp, prefix, prefix ? strlen(prefix) : 0) < 0
	    || nus_output_pend_str_add(wrp, uri, uri ? strlen(uri) : 0) < 0
	    || nus_output_pend_insert(wrp, at, NUS_OUTPUT_PEND_NS, off) == NULL)
	return nus_output_rc(wrp, -1);

    return 0;
}

/* The slot after the open element's held declarations */
static unsigned
nus_output_ns_slot (nus_output_writer_t *wrp)
{
    unsigned at = 0;
    while (at < wrp->nwr_pend_count
	   && wrp->nwr_pend[at].nopd_kind == NUS_OUTPUT_PEND_NS)
	at += 1;
    return at;
}

/*
 * Declarations are held ahead of the attributes, so a sink sees them
 * first.  One already in scope with the same URI isn't repeated.
 */
int
nus_output_ns (nus_output_writer_t *wrp, const char *prefix, const char *uri)
{
    if (!wrp->nwr_attribs_open)
	return nus_output_rc(wrp, -1); /* Too late for this element */

    if (nus_output_uri_same(nus_output_ns_lookup(wrp, prefix), uri))
	return 0;

    return nus_output_ns_add(wrp, prefix, uri, nus_output_ns_slot(wrp));
}

/*
 * Declare "prefix" as "uri" at slot *atp, moving *atp past it, unless
 * it is already in scope.  There's nothing to declare for no URI or
 * for the "xml" prefix.  No namespace ("") is declared only for no
 * prefix (xmlns=""), when a default is in scope.  The strings may
 * live in buffers that adding moves, so they're copied first.
 */
static int
nus_output_ns_need (nus_output_writer_t *wrp, const char *prefix,
		    const char *uri, unsigned *atp)
{
    if (uri == NULL)
	return 0;
    if (*uri == '\0' && prefix && *prefix)
	return 0;
    if (prefix && strcmp(prefix, "xml") == 0)
	return 0;
    if (nus_output_uri_same(nus_output_ns_lookup(wrp, prefix), uri))
	return 0;

    char *pcopy = (prefix && *prefix) ? strdup(prefix) : NULL;
    char *ucopy = strdup(uri);
    int rc = -1;
    if (ucopy && (pcopy || prefix == NULL || *prefix == '\0'))
	rc = nus_output_ns_add(wrp, pcopy, ucopy, *atp);
    free(pcopy);
    free(ucopy);

    if (rc == 0)
	*atp += 1;
    return nus_output_rc(wrp, rc);
}

/*
 * Namespace fixup: declare any namespace the open element or a held
 * attribute uses that isn't in scope.  The declarations go after the
 * held ones and ahead of the attributes.
 */
static int
nus_output_ns_fixup (nus_output_writer_t *wrp)
{
    if (wrp->nwr_depth == 0)
	return 0;

    unsigned at = nus_output_ns_slot(wrp);

    const char *prefix = wrp->nwr_names + wrp->nwr_offsets[wrp->nwr_depth - 1];
    const char *uri = prefix + strlen(prefix) + 1;
    if (nus_output_ns_need(wrp, nus_output_names_get(prefix),
			   nus_output_pend_str_get(uri), &at) < 0)
	return -1;

    for (unsigned i = at; i < wrp->nwr_pend_count; i++) {
	if (wrp->nwr_pend[i].nopd_kind != NUS_OUTPUT_PEND_ATTRIB)
	    continue;

	const char *cp = wrp->nwr_pend_buf + wrp->nwr_pend[i].nopd_off;
	prefix = nus_output_pend_str_get(cp);
	if (prefix == NULL || *prefix == '\0')
	    continue;

	uri = nus_output_pend_str_get(nus_output_pend_str_next(cp));
	unsigned before = at;
	if (nus_output_ns_need(wrp, prefix, uri, &at) < 0)
	    return -1;
	if (at != before)
	    i += 1;		/* Our attribute moved up a slot */
    }

    return 0;
}

const char *
nus_output_ns_lookup (nus_output_writer_t *wrp, const char *prefix)
{
    if (prefix == NULL)
	prefix = "";

    /* Innermost first, so a nearer declaration hides an outer one */
    for (unsigned i = wrp->nwr_ns_count; i > 0; i--) {
	const char *cp = wrp->nwr_names + wrp->nwr_ns[i - 1];
	if (strcmp(cp, prefix) == 0)
	    return nus_output_names_get(cp + strlen(cp) + 1);
    }

    return NULL;
}

int
nus_output_attrib (nus_output_writer_t *wrp, const char *prefix,
		   const char *uri, const char *name, const char *value)
{
    if (!wrp->nwr_attribs_open)
	return nus_output_rc(wrp, -1); /* Too late for this element */

    size_t off = wrp->nwr_pend_len;
    if (nus_output_pend_str_add(wrp, prefix, prefix ? strlen(prefix) : 0) < 0
	    || nus_output_pend_str_add(wrp, uri, uri ? strlen(uri) : 0) < 0
	    || nus_output_pend_str_add(wrp, name, name ? strlen(name) : 0) < 0
	    || nus_output_pend_str_add(wrp, value,
				       value ? strlen(value) : 0) < 0)
	return nus_output_rc(wrp, -1);

    size_t nlen = name ? strlen(name) : 0;
    size_t plen = (prefix && *prefix) ? strlen(prefix) : 0;
    char *key = malloc(plen + 1 + nlen + 1);
    if (key == NULL)
	return nus_output_rc(wrp, -1);

    size_t keylen = 0;
    if (plen) {
	memcpy(key, prefix, plen);
	key[plen] = ':';
	keylen = plen + 1;
    }
    if (nlen)
	memcpy(key + keylen, name, nlen);
    keylen += nlen;

    int rc = nus_output_pend_place(wrp, NUS_OUTPUT_PEND_ATTRIB, off,
				   key, keylen);
    free(key);
    return nus_output_rc(wrp, rc);
}

const char *
nus_output_escape_char (int ch, int attrib)
{
    switch (ch) {
    case '&':
	return "&amp;";
    case '<':
	return "&lt;";
    case '>':
	return "&gt;";
    case '"':
	return attrib ? "&quot;" : NULL;
    case '\t':
	return attrib ? "&#9;" : NULL;
    case '\n':
	return attrib ? "&#10;" : NULL;
    case '\r':
	return "&#13;";
    }

    return NULL;
}

/*
 * Append name="value" to the attribute string in xbp, as
 * pin_insert_open() parses it.  The value is escaped (see
 * nus_output_escape_char); pin_insert_open() decodes it.
 */
void
nus_output_append_attrib (xo_buffer_t *xbp, const char *name,
			  const char *value)
{
    if (!xo_buf_is_empty(xbp))
	xo_buf_append(xbp, " ", 1);
    xo_buf_append_str(xbp, name);
    xo_buf_append(xbp, "=\"", 2);

    const char *run = value;
    const char *cp;

    for (cp = value; *cp; cp++) {
	const char *esc = nus_output_escape_char((unsigned char) *cp, 1);
	if (esc == NULL)
	    continue;

	xo_buf_append(xbp, run, cp - run);
	xo_buf_append_str(xbp, esc);
	run = cp + 1;
    }
    xo_buf_append(xbp, run, cp - run);

    xo_buf_append(xbp, "\"", 1);
}

/*
 * Raw text is held whole, unless a name in it is already held; then
 * each pair is placed on its own, so that one replaces the old.
 */
int
nus_output_attrib_raw (nus_output_writer_t *wrp, const char *text)
{
    if (!wrp->nwr_attribs_open)
	return nus_output_rc(wrp, -1); /* Too late for this element */

    const char *pp, *ep;
    size_t nlen, ps, pe;
    int clash = FALSE;

    if (text) {
	for (pp = text; (pp = nus_output_raw_pair(pp, &nlen, &ep)) != NULL;
	     pp = ep) {
	    if (nus_output_pend_find(wrp, pp, nlen, &ps, &pe) >= 0) {
		clash = TRUE;
		break;
	    }
	}
    }

    if (!clash) {
	size_t off = wrp->nwr_pend_len;
	if (nus_output_pend_str_add(wrp, text, text ? strlen(text) : 0) < 0
		|| nus_output_pend_insert(wrp, wrp->nwr_pend_count,
					  NUS_OUTPUT_PEND_RAW, off) == NULL)
	    return nus_output_rc(wrp, -1);
	return 0;
    }

    for (pp = text; (pp = nus_output_raw_pair(pp, &nlen, &ep)) != NULL;
	 pp = ep) {
	size_t off = wrp->nwr_pend_len;
	if (nus_output_pend_str_add(wrp, pp, ep - pp) < 0
		|| nus_output_pend_place(wrp, NUS_OUTPUT_PEND_RAW, off,
					 pp, nlen) < 0)
	    return nus_output_rc(wrp, -1);
    }

    return 0;
}

/*
 * Explicit end of attributes.  Normally the first child sends it; this
 * is for a caller that knows the element will have children (or that
 * must match output that always ended the start tag).
 */
int
nus_output_end_attribs (nus_output_writer_t *wrp)
{
    return nus_output_content(wrp);
}

int
nus_output_text (nus_output_writer_t *wrp, const char *data, size_t len,
		 unsigned flags)
{
    if (nus_output_content(wrp) < 0)
	return -1;

    return nus_output_rc(wrp, NUS_OUTPUT_CALL(wrp, nof_text,
					      data, len, flags));
}

int
nus_output_comment (nus_output_writer_t *wrp, const char *data)
{
    if (nus_output_content(wrp) < 0)
	return -1;

    return nus_output_rc(wrp, NUS_OUTPUT_CALL(wrp, nof_comment, data));
}

int
nus_output_pi (nus_output_writer_t *wrp, const char *target,
	       const char *data)
{
    if (nus_output_content(wrp) < 0)
	return -1;

    return nus_output_rc(wrp, NUS_OUTPUT_CALL(wrp, nof_pi, target, data));
}

int
nus_output_close (nus_output_writer_t *wrp)
{
    if (wrp->nwr_depth == 0)
	return nus_output_rc(wrp, -1); /* Nothing open */

    /* A close with no children gets no end_attribs */
    int rc = 0;
    if (wrp->nwr_attribs_open && (nus_output_ns_fixup(wrp) < 0
				 || nus_output_pend_flush(wrp) < 0))
	rc = -1;
    wrp->nwr_attribs_open = 0;
    wrp->nwr_depth -= 1;

    size_t start = wrp->nwr_offsets[wrp->nwr_depth];
    const char *prefix = wrp->nwr_names + start;
    const char *uri = prefix + strlen(prefix) + 1;
    const char *name = uri + strlen(uri) + 1;

    if (NUS_OUTPUT_CALL(wrp, nof_close, nus_output_names_get(prefix),
			nus_output_pend_str_get(uri),
			nus_output_names_get(name)) < 0)
	rc = -1;

    /* Drop the element's names and its namespace declarations */
    wrp->nwr_names_len = start;
    while (wrp->nwr_ns_count > 0 && wrp->nwr_ns[wrp->nwr_ns_count - 1] >= start)
	wrp->nwr_ns_count -= 1;

    return nus_output_rc(wrp, rc);
}

int
nus_output_finish (nus_output_writer_t *wrp)
{
    int rc = 0;

    /* Close anything left open, so the sink sees a balanced stream */
    while (wrp->nwr_depth > 0) {
	if (nus_output_close(wrp) < 0)
	    rc = -1;
    }

    if (nus_output_rc(wrp, NUS_OUTPUT_CALL(wrp, nof_finish)) < 0)
	rc = -1;

    return rc;
}

void
nus_output_error (nus_output_writer_t *wrp, nus_output_severity_t sev,
		  const nus_output_loc_t *locp, const char *fmt, ...)
{
    char buf[2048];
    va_list vap;

    va_start(vap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, vap);
    va_end(vap);

    if (wrp->nwr_sink.no_funcs && wrp->nwr_sink.no_funcs->nof_error)
	wrp->nwr_sink.no_funcs->nof_error(wrp->nwr_sink.no_opaque, sev,
				       locp, buf);
    else
	fprintf(stderr, "%s\n", buf);
}

/*
 * The fan-out sink.  Each callback passes the event to every sink in
 * the list; the result is -1 if any of them fails.
 */
typedef struct nus_output_fanout_s {
    nus_output_t *nfo_sinks;	/* Sinks, in order */
    unsigned nfo_count;		/* Sinks in use */
    unsigned nfo_size;		/* Sinks allocated */
} nus_output_fanout_t;

/*
 * Hand the event on to every sink.  _pass is the callback's _PASS
 * list (its arguments after "opaque", with a leading comma).
 */
#define NUS_OUTPUT_FANOUT(_opaque, _fn, _pass)				\
    do {								\
	nus_output_fanout_t *_fop = (_opaque);				\
	int _rc = 0;							\
	for (unsigned _i = 0; _i < _fop->nfo_count; _i++) {		\
	    nus_output_t *_sp = &_fop->nfo_sinks[_i];			\
	    if (_sp->no_funcs && _sp->no_funcs->_fn				\
		    && _sp->no_funcs->_fn(_sp->no_opaque _pass) < 0)	\
		_rc = -1;						\
	}								\
	return _rc;							\
    } while (0)

static int
nus_output_fanout_start (NUS_OUTPUT_START_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_start, NUS_OUTPUT_START_PASS);
}

static int
nus_output_fanout_open (NUS_OUTPUT_OPEN_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_open, NUS_OUTPUT_OPEN_PASS);
}

static int
nus_output_fanout_ns (NUS_OUTPUT_NS_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_ns, NUS_OUTPUT_NS_PASS);
}

static int
nus_output_fanout_attrib (NUS_OUTPUT_ATTRIB_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_attrib, NUS_OUTPUT_ATTRIB_PASS);
}

static int
nus_output_fanout_attrib_raw (NUS_OUTPUT_ATTRIB_RAW_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_attrib_raw, NUS_OUTPUT_ATTRIB_RAW_PASS);
}

static int
nus_output_fanout_end_attribs (NUS_OUTPUT_END_ATTRIBS_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_end_attribs, NUS_OUTPUT_END_ATTRIBS_PASS);
}

static int
nus_output_fanout_text (NUS_OUTPUT_TEXT_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_text, NUS_OUTPUT_TEXT_PASS);
}

static int
nus_output_fanout_comment (NUS_OUTPUT_COMMENT_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_comment, NUS_OUTPUT_COMMENT_PASS);
}

static int
nus_output_fanout_pi (NUS_OUTPUT_PI_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_pi, NUS_OUTPUT_PI_PASS);
}

static int
nus_output_fanout_close (NUS_OUTPUT_CLOSE_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_close, NUS_OUTPUT_CLOSE_PASS);
}

static int
nus_output_fanout_finish (NUS_OUTPUT_FINISH_ARGS)
{
    NUS_OUTPUT_FANOUT(opaque, nof_finish, NUS_OUTPUT_FINISH_PASS);
}

/*
 * An error goes to every sink that takes errors; if none does, it
 * goes to stderr, so it is never lost.
 */
static void
nus_output_fanout_error (NUS_OUTPUT_ERROR_ARGS)
{
    nus_output_fanout_t *fop = opaque;
    int sent = 0;

    for (unsigned i = 0; i < fop->nfo_count; i++) {
	nus_output_t *sp = &fop->nfo_sinks[i];
	if (sp->no_funcs && sp->no_funcs->nof_error) {
	    sp->no_funcs->nof_error(sp->no_opaque NUS_OUTPUT_ERROR_PASS);
	    sent = 1;
	}
    }

    if (!sent)
	fprintf(stderr, "%s\n", msg);
}

static void
nus_output_fanout_free (NUS_OUTPUT_FREE_ARGS)
{
    nus_output_fanout_t *fop = opaque;

    if (fop == NULL)
	return;

    for (unsigned i = 0; i < fop->nfo_count; i++)
	nus_output_free(&fop->nfo_sinks[i]);

    free(fop->nfo_sinks);
    free(fop);
}

static const nus_output_funcs_t nus_output_fanout_funcs = {
    .nof_version     = NUS_OUTPUT_FUNCS_VERSION,
    .nof_name        = "fanout",
    .nof_start       = nus_output_fanout_start,
    .nof_open        = nus_output_fanout_open,
    .nof_ns          = nus_output_fanout_ns,
    .nof_attrib      = nus_output_fanout_attrib,
    .nof_attrib_raw  = nus_output_fanout_attrib_raw,
    .nof_end_attribs = nus_output_fanout_end_attribs,
    .nof_text        = nus_output_fanout_text,
    .nof_comment     = nus_output_fanout_comment,
    .nof_pi          = nus_output_fanout_pi,
    .nof_close       = nus_output_fanout_close,
    .nof_finish      = nus_output_fanout_finish,
    .nof_error       = nus_output_fanout_error,
    .nof_free        = nus_output_fanout_free,
};

int
nus_output_fanout_init (nus_output_t *sinkp)
{
    nus_output_fanout_t *fop = calloc(1, sizeof(*fop));
    if (fop == NULL)
	return -1;

    sinkp->no_funcs = &nus_output_fanout_funcs;
    sinkp->no_opaque = fop;
    return 0;
}

int
nus_output_fanout_add (nus_output_t *fanoutp, const nus_output_t *sinkp)
{
    if (fanoutp->no_funcs != &nus_output_fanout_funcs)
	return -1;

    nus_output_fanout_t *fop = fanoutp->no_opaque;

    if (fop->nfo_count + 1 > fop->nfo_size) {
	unsigned newsize = fop->nfo_size ? fop->nfo_size * 2 : 4;
	nus_output_t *np = realloc(fop->nfo_sinks, newsize * sizeof(*np));
	if (np == NULL)
	    return -1;

	fop->nfo_sinks = np;
	fop->nfo_size = newsize;
    }

    fop->nfo_sinks[fop->nfo_count] = *sinkp;
    fop->nfo_count += 1;
    return 0;
}

unsigned
nus_output_fanout_count (const nus_output_t *fanoutp)
{
    if (fanoutp->no_funcs != &nus_output_fanout_funcs)
	return 0;

    const nus_output_fanout_t *fop = fanoutp->no_opaque;
    return fop->nfo_count;
}

void
nus_output_stack_init (nus_output_stack_t *stackp)
{
    memset(stackp, 0, sizeof(*stackp));
}

/*
 * Pop (and clean up) every writer.  The stack doesn't own the sinks;
 * whoever pushed a sink frees it.
 */
void
nus_output_stack_cleanup (nus_output_stack_t *stackp)
{
    while (stackp->nos_depth > 0)
	nus_output_stack_pop(stackp);

    free(stackp->nos_writers);
    memset(stackp, 0, sizeof(*stackp));
}

/*
 * Push a writer for the sink.  The returned pointer is good until the
 * next push (the array can move).
 */
nus_output_writer_t *
nus_output_stack_push (nus_output_stack_t *stackp, const nus_output_t *sinkp)
{
    if (stackp->nos_depth + 1 > stackp->nos_size) {
	unsigned newsize = stackp->nos_size ? stackp->nos_size * 2 : 4;
	nus_output_writer_t *np = realloc(stackp->nos_writers,
					  newsize * sizeof(*np));
	if (np == NULL)
	    return NULL;

	stackp->nos_writers = np;
	stackp->nos_size = newsize;
    }

    nus_output_writer_t *wrp = &stackp->nos_writers[stackp->nos_depth];
    nus_output_writer_init(wrp, sinkp);
    stackp->nos_depth += 1;

    return wrp;
}

void
nus_output_stack_pop (nus_output_stack_t *stackp)
{
    if (stackp->nos_depth == 0)
	return;

    stackp->nos_depth -= 1;
    nus_output_writer_cleanup(&stackp->nos_writers[stackp->nos_depth]);
}
