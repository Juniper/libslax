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
 * pin_output -- the writer (engine side of a sink), the fan-out sink
 * and the destination stack.  See pin_output.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "slaxconfig.h"
#include <libpin/pin_output.h>

#define PIN_OUTPUT_CALL(_wrp, _fn, _args...)				\
    (((_wrp)->pw_sink.po_funcs && (_wrp)->pw_sink.po_funcs->_fn)		\
     ? (_wrp)->pw_sink.po_funcs->_fn((_wrp)->pw_sink.po_opaque, ## _args) \
     : 0)

static int pin_output_ns_fixup(pin_output_writer_t *wrp);

/* Record a failure; once failed, a writer stays failed */
static int
pin_output_rc (pin_output_writer_t *wrp, int rc)
{
    if (rc < 0)
	wrp->pw_failed = 1;
    return rc;
}

void
pin_output_free (pin_output_t *sinkp)
{
    if (sinkp == NULL)
	return;

    if (sinkp->po_funcs && sinkp->po_funcs->pof_free)
	sinkp->po_funcs->pof_free(sinkp->po_opaque);

    sinkp->po_funcs = NULL;
    sinkp->po_opaque = NULL;
}

void
pin_output_writer_init (pin_output_writer_t *wrp, const pin_output_t *sinkp)
{
    memset(wrp, 0, sizeof(*wrp));
    if (sinkp)
	wrp->pw_sink = *sinkp;
}

void
pin_output_writer_cleanup (pin_output_writer_t *wrp)
{
    free(wrp->pw_names);
    free(wrp->pw_offsets);
    free(wrp->pw_ns);
    free(wrp->pw_pend);
    free(wrp->pw_pend_buf);
    memset(wrp, 0, sizeof(*wrp));
}

/* Append 'len' bytes of 'str', and a NUL, to a growing buffer */
static int
pin_output_buf_add (char **bufp, size_t *lenp, size_t *sizep,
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

/* Append one string (NULL is stored as an empty string) to pw_names */
static int
pin_output_names_add (pin_output_writer_t *wrp, const char *str)
{
    return pin_output_buf_add(&wrp->pw_names, &wrp->pw_names_len,
			      &wrp->pw_names_size, str,
			      str ? strlen(str) : 0);
}

/* Turn a stored empty string back into NULL */
static const char *
pin_output_names_get (const char *cp)
{
    return (cp && *cp) ? cp : NULL;
}

/*
 * Held strings keep NULL apart from "", since a sink may treat an
 * empty URI (an undeclaration) differently from none.  NULL is stored
 * as PIN_OUTPUT_PEND_NULL, a byte no name or value holds.
 */
#define PIN_OUTPUT_PEND_NULL "\001"

static int
pin_output_pend_str_add (pin_output_writer_t *wrp, const char *str,
			 size_t len)
{
    if (str == NULL) {
	str = PIN_OUTPUT_PEND_NULL;
	len = 1;
    }

    return pin_output_buf_add(&wrp->pw_pend_buf, &wrp->pw_pend_len,
			      &wrp->pw_pend_buf_size, str, len);
}

static const char *
pin_output_pend_str_get (const char *cp)
{
    return strcmp(cp, PIN_OUTPUT_PEND_NULL) == 0 ? NULL : cp;
}

/* The string after 'cp' in a held entry */
static const char *
pin_output_pend_str_next (const char *cp)
{
    return cp + strlen(cp) + 1;
}

/* Make room for a held entry at slot 'at', moving later ones up */
static pin_output_pend_t *
pin_output_pend_insert (pin_output_writer_t *wrp, unsigned at,
			unsigned kind, size_t off)
{
    if (wrp->pw_pend_count + 1 > wrp->pw_pend_size) {
	unsigned newsize = wrp->pw_pend_size ? wrp->pw_pend_size * 2 : 16;
	pin_output_pend_t *np = realloc(wrp->pw_pend, newsize * sizeof(*np));
	if (np == NULL)
	    return NULL;

	wrp->pw_pend = np;
	wrp->pw_pend_size = newsize;
    }

    memmove(&wrp->pw_pend[at + 1], &wrp->pw_pend[at],
	    (wrp->pw_pend_count - at) * sizeof(*wrp->pw_pend));
    wrp->pw_pend_count += 1;

    pin_output_pend_t *pop = &wrp->pw_pend[at];
    pop->pop_kind = kind;
    pop->pop_off = off;
    return pop;
}

static int
pin_output_is_space (int ch)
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
pin_output_raw_pair (const char *cp, size_t *namelenp, const char **endp)
{
    while (pin_output_is_space(*cp))
	cp += 1;

    const char *start = cp;
    while (*cp && *cp != '=' && !pin_output_is_space(*cp))
	cp += 1;

    *namelenp = cp - start;
    if (*namelenp == 0)
	return NULL;

    while (pin_output_is_space(*cp))
	cp += 1;
    if (*cp != '=')
	return NULL;

    cp += 1;
    while (pin_output_is_space(*cp))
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
pin_output_attrib_is (const char *prefix, const char *name,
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
pin_output_pend_find (pin_output_writer_t *wrp, const char *key,
		      size_t keylen, size_t *psp, size_t *pep)
{
    for (unsigned i = 0; i < wrp->pw_pend_count; i++) {
	pin_output_pend_t *pop = &wrp->pw_pend[i];
	const char *cp = wrp->pw_pend_buf + pop->pop_off;

	if (pop->pop_kind == PIN_OUTPUT_PEND_ATTRIB) {
	    const char *prefix = pin_output_pend_str_get(cp);
	    const char *uri = pin_output_pend_str_next(cp);
	    const char *name = pin_output_pend_str_next(uri);
	    if (pin_output_attrib_is(prefix, name, key, keylen))
		return (int) i;

	} else if (pop->pop_kind == PIN_OUTPUT_PEND_RAW) {
	    const char *ep;
	    size_t nlen;
	    for (const char *pp = cp;
		 (pp = pin_output_raw_pair(pp, &nlen, &ep)) != NULL; pp = ep) {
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
 * Hold a new attribute, whose strings are at 'off' in pw_pend_buf.
 * One already held with the same name is replaced where it stands; if
 * that one is in raw text, the text on either side of it is kept on
 * either side of the new one.
 */
static int
pin_output_pend_place (pin_output_writer_t *wrp, unsigned kind, size_t off,
		       const char *key, size_t keylen)
{
    size_t ps = 0, pe = 0;
    int idx = pin_output_pend_find(wrp, key, keylen, &ps, &pe);

    if (idx < 0)
	return pin_output_pend_insert(wrp, wrp->pw_pend_count, kind, off)
	    ? 0 : -1;

    unsigned at = (unsigned) idx;
    if (wrp->pw_pend[at].pop_kind != PIN_OUTPUT_PEND_RAW) {
	wrp->pw_pend[at].pop_kind = kind;
	wrp->pw_pend[at].pop_off = off;
	return 0;
    }

    /* The raw text moves when pw_pend_buf grows, so split a copy */
    char *copy = strdup(wrp->pw_pend_buf + wrp->pw_pend[at].pop_off);
    if (copy == NULL)
	return -1;

    int rc = 0;
    size_t before = ps;
    while (before > 0 && pin_output_is_space(copy[before - 1]))
	before -= 1;

    const char *after = copy + pe;
    while (pin_output_is_space(*after))
	after += 1;

    if (before > 0) {
	wrp->pw_pend[at].pop_off = wrp->pw_pend_len;
	if (pin_output_pend_str_add(wrp, copy, before) < 0
		|| pin_output_pend_insert(wrp, at + 1, kind, off) == NULL)
	    rc = -1;
	at += 1;
    } else {
	wrp->pw_pend[at].pop_kind = kind;
	wrp->pw_pend[at].pop_off = off;
    }

    if (rc == 0 && *after) {
	size_t aoff = wrp->pw_pend_len;
	if (pin_output_pend_str_add(wrp, after, strlen(after)) < 0
		|| pin_output_pend_insert(wrp, at + 1, PIN_OUTPUT_PEND_RAW,
					  aoff) == NULL)
	    rc = -1;
    }

    free(copy);
    return rc;
}

/* Send the open element's held declarations and attributes */
static int
pin_output_pend_flush (pin_output_writer_t *wrp)
{
    int rc = 0;

    for (unsigned i = 0; i < wrp->pw_pend_count; i++) {
	pin_output_pend_t *pop = &wrp->pw_pend[i];
	const char *cp = wrp->pw_pend_buf + pop->pop_off;
	const char *uri, *name, *value;
	int frc = 0;

	switch (pop->pop_kind) {
	case PIN_OUTPUT_PEND_NS:
	    uri = pin_output_pend_str_next(cp);
	    frc = PIN_OUTPUT_CALL(wrp, pof_ns, pin_output_pend_str_get(cp),
				  pin_output_pend_str_get(uri));
	    break;

	case PIN_OUTPUT_PEND_ATTRIB:
	    uri = pin_output_pend_str_next(cp);
	    name = pin_output_pend_str_next(uri);
	    value = pin_output_pend_str_next(name);
	    frc = PIN_OUTPUT_CALL(wrp, pof_attrib, pin_output_pend_str_get(cp),
				  pin_output_pend_str_get(uri),
				  pin_output_pend_str_get(name),
				  pin_output_pend_str_get(value));
	    break;

	case PIN_OUTPUT_PEND_RAW:
	    frc = PIN_OUTPUT_CALL(wrp, pof_attrib_raw,
				  pin_output_pend_str_get(cp));
	    break;
	}

	if (frc < 0)
	    rc = -1;
    }

    wrp->pw_pend_count = 0;
    wrp->pw_pend_len = 0;
    return pin_output_rc(wrp, rc);
}

/* Send the held attributes and end_attribs, if not sent yet */
static int
pin_output_content (pin_output_writer_t *wrp)
{
    if (!wrp->pw_attribs_open)
	return 0;

    wrp->pw_attribs_open = 0;

    int rc = 0;
    if (pin_output_ns_fixup(wrp) < 0 || pin_output_pend_flush(wrp) < 0)
	rc = -1;
    if (PIN_OUTPUT_CALL(wrp, pof_end_attribs) < 0)
	rc = -1;

    return pin_output_rc(wrp, rc);
}

int
pin_output_start (pin_output_writer_t *wrp)
{
    return pin_output_rc(wrp, PIN_OUTPUT_CALL(wrp, pof_start));
}

int
pin_output_open (pin_output_writer_t *wrp, const char *prefix,
		 const char *uri, const char *name)
{
    if (pin_output_content(wrp) < 0)
	return -1;

    if (wrp->pw_depth + 1 > wrp->pw_offsets_size) {
	unsigned newsize = wrp->pw_offsets_size ? wrp->pw_offsets_size * 2 : 32;
	size_t *op = realloc(wrp->pw_offsets, newsize * sizeof(*op));
	if (op == NULL)
	    return pin_output_rc(wrp, -1);

	wrp->pw_offsets = op;
	wrp->pw_offsets_size = newsize;
    }

    size_t start = wrp->pw_names_len;
    if (pin_output_names_add(wrp, prefix) < 0
	    || pin_output_names_add(wrp, uri) < 0
	    || pin_output_names_add(wrp, name) < 0) {
	wrp->pw_names_len = start;
	return pin_output_rc(wrp, -1);
    }

    wrp->pw_offsets[wrp->pw_depth] = start;
    wrp->pw_depth += 1;
    wrp->pw_attribs_open = 1;

    return pin_output_rc(wrp, PIN_OUTPUT_CALL(wrp, pof_open,
					      prefix, uri, name));
}

/* Are two URIs the same?  NULL and "" are both no URI */
static int
pin_output_uri_same (const char *a, const char *b)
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
pin_output_ns_add (pin_output_writer_t *wrp, const char *prefix,
		   const char *uri, unsigned at)
{
    if (wrp->pw_ns_count + 1 > wrp->pw_ns_size) {
	unsigned newsize = wrp->pw_ns_size ? wrp->pw_ns_size * 2 : 16;
	size_t *np = realloc(wrp->pw_ns, newsize * sizeof(*np));
	if (np == NULL)
	    return pin_output_rc(wrp, -1);

	wrp->pw_ns = np;
	wrp->pw_ns_size = newsize;
    }

    size_t start = wrp->pw_names_len;
    if (pin_output_names_add(wrp, prefix) < 0
	    || pin_output_names_add(wrp, uri) < 0) {
	wrp->pw_names_len = start;
	return pin_output_rc(wrp, -1);
    }

    wrp->pw_ns[wrp->pw_ns_count] = start;
    wrp->pw_ns_count += 1;

    /* Held with the attributes, so the sink sees them in order */
    size_t off = wrp->pw_pend_len;
    if (pin_output_pend_str_add(wrp, prefix, prefix ? strlen(prefix) : 0) < 0
	    || pin_output_pend_str_add(wrp, uri, uri ? strlen(uri) : 0) < 0
	    || pin_output_pend_insert(wrp, at, PIN_OUTPUT_PEND_NS, off) == NULL)
	return pin_output_rc(wrp, -1);

    return 0;
}

/* The slot after the open element's held declarations */
static unsigned
pin_output_ns_slot (pin_output_writer_t *wrp)
{
    unsigned at = 0;
    while (at < wrp->pw_pend_count
	   && wrp->pw_pend[at].pop_kind == PIN_OUTPUT_PEND_NS)
	at += 1;
    return at;
}

/*
 * Declarations are held ahead of the attributes, so a sink sees them
 * first.  One already in scope with the same URI isn't repeated.
 */
int
pin_output_ns (pin_output_writer_t *wrp, const char *prefix, const char *uri)
{
    if (!wrp->pw_attribs_open)
	return pin_output_rc(wrp, -1); /* Too late for this element */

    if (pin_output_uri_same(pin_output_ns_lookup(wrp, prefix), uri))
	return 0;

    return pin_output_ns_add(wrp, prefix, uri, pin_output_ns_slot(wrp));
}

/*
 * Declare "prefix" as "uri" at slot *atp, moving *atp past it, unless
 * it is already in scope.  There's nothing to declare for no URI or
 * for the "xml" prefix.  The strings may live in buffers that adding
 * moves, so they're copied first.
 */
static int
pin_output_ns_need (pin_output_writer_t *wrp, const char *prefix,
		    const char *uri, unsigned *atp)
{
    if (uri == NULL || *uri == '\0')
	return 0;
    if (prefix && strcmp(prefix, "xml") == 0)
	return 0;
    if (pin_output_uri_same(pin_output_ns_lookup(wrp, prefix), uri))
	return 0;

    char *pcopy = (prefix && *prefix) ? strdup(prefix) : NULL;
    char *ucopy = strdup(uri);
    int rc = -1;
    if (ucopy && (pcopy || prefix == NULL || *prefix == '\0'))
	rc = pin_output_ns_add(wrp, pcopy, ucopy, *atp);
    free(pcopy);
    free(ucopy);

    if (rc == 0)
	*atp += 1;
    return pin_output_rc(wrp, rc);
}

/*
 * Namespace fixup: declare any namespace the open element or a held
 * attribute uses that isn't in scope.  The declarations go after the
 * held ones and ahead of the attributes.
 */
static int
pin_output_ns_fixup (pin_output_writer_t *wrp)
{
    if (wrp->pw_depth == 0)
	return 0;

    unsigned at = pin_output_ns_slot(wrp);

    const char *prefix = wrp->pw_names + wrp->pw_offsets[wrp->pw_depth - 1];
    const char *uri = prefix + strlen(prefix) + 1;
    if (pin_output_ns_need(wrp, pin_output_names_get(prefix),
			   pin_output_names_get(uri), &at) < 0)
	return -1;

    for (unsigned i = at; i < wrp->pw_pend_count; i++) {
	if (wrp->pw_pend[i].pop_kind != PIN_OUTPUT_PEND_ATTRIB)
	    continue;

	const char *cp = wrp->pw_pend_buf + wrp->pw_pend[i].pop_off;
	prefix = pin_output_pend_str_get(cp);
	if (prefix == NULL || *prefix == '\0')
	    continue;

	uri = pin_output_pend_str_get(pin_output_pend_str_next(cp));
	unsigned before = at;
	if (pin_output_ns_need(wrp, prefix, uri, &at) < 0)
	    return -1;
	if (at != before)
	    i += 1;		/* Our attribute moved up a slot */
    }

    return 0;
}

const char *
pin_output_ns_lookup (pin_output_writer_t *wrp, const char *prefix)
{
    if (prefix == NULL)
	prefix = "";

    /* Innermost first, so a nearer declaration hides an outer one */
    for (unsigned i = wrp->pw_ns_count; i > 0; i--) {
	const char *cp = wrp->pw_names + wrp->pw_ns[i - 1];
	if (strcmp(cp, prefix) == 0)
	    return pin_output_names_get(cp + strlen(cp) + 1);
    }

    return NULL;
}

int
pin_output_attrib (pin_output_writer_t *wrp, const char *prefix,
		   const char *uri, const char *name, const char *value)
{
    if (!wrp->pw_attribs_open)
	return pin_output_rc(wrp, -1); /* Too late for this element */

    size_t off = wrp->pw_pend_len;
    if (pin_output_pend_str_add(wrp, prefix, prefix ? strlen(prefix) : 0) < 0
	    || pin_output_pend_str_add(wrp, uri, uri ? strlen(uri) : 0) < 0
	    || pin_output_pend_str_add(wrp, name, name ? strlen(name) : 0) < 0
	    || pin_output_pend_str_add(wrp, value,
				       value ? strlen(value) : 0) < 0)
	return pin_output_rc(wrp, -1);

    size_t nlen = name ? strlen(name) : 0;
    size_t plen = (prefix && *prefix) ? strlen(prefix) : 0;
    char *key = malloc(plen + 1 + nlen + 1);
    if (key == NULL)
	return pin_output_rc(wrp, -1);

    size_t keylen = 0;
    if (plen) {
	memcpy(key, prefix, plen);
	key[plen] = ':';
	keylen = plen + 1;
    }
    if (nlen)
	memcpy(key + keylen, name, nlen);
    keylen += nlen;

    int rc = pin_output_pend_place(wrp, PIN_OUTPUT_PEND_ATTRIB, off,
				   key, keylen);
    free(key);
    return pin_output_rc(wrp, rc);
}

const char *
pin_output_escape_char (int ch, int attrib)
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
 * pin_output_escape_char); pin_insert_open() decodes it.
 */
void
pin_output_append_attrib (xo_buffer_t *xbp, const char *name,
			  const char *value)
{
    if (!xo_buf_is_empty(xbp))
	xo_buf_append(xbp, " ", 1);
    xo_buf_append_str(xbp, name);
    xo_buf_append(xbp, "=\"", 2);

    const char *run = value;
    const char *cp;

    for (cp = value; *cp; cp++) {
	const char *esc = pin_output_escape_char((unsigned char) *cp, 1);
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
pin_output_attrib_raw (pin_output_writer_t *wrp, const char *text)
{
    if (!wrp->pw_attribs_open)
	return pin_output_rc(wrp, -1); /* Too late for this element */

    const char *pp, *ep;
    size_t nlen, ps, pe;
    int clash = FALSE;

    if (text) {
	for (pp = text; (pp = pin_output_raw_pair(pp, &nlen, &ep)) != NULL;
	     pp = ep) {
	    if (pin_output_pend_find(wrp, pp, nlen, &ps, &pe) >= 0) {
		clash = TRUE;
		break;
	    }
	}
    }

    if (!clash) {
	size_t off = wrp->pw_pend_len;
	if (pin_output_pend_str_add(wrp, text, text ? strlen(text) : 0) < 0
		|| pin_output_pend_insert(wrp, wrp->pw_pend_count,
					  PIN_OUTPUT_PEND_RAW, off) == NULL)
	    return pin_output_rc(wrp, -1);
	return 0;
    }

    for (pp = text; (pp = pin_output_raw_pair(pp, &nlen, &ep)) != NULL;
	 pp = ep) {
	size_t off = wrp->pw_pend_len;
	if (pin_output_pend_str_add(wrp, pp, ep - pp) < 0
		|| pin_output_pend_place(wrp, PIN_OUTPUT_PEND_RAW, off,
					 pp, nlen) < 0)
	    return pin_output_rc(wrp, -1);
    }

    return 0;
}

/*
 * Explicit end of attributes.  Normally the first child sends it; this
 * is for a caller that knows the element will have children (or that
 * must match output that always ended the start tag).
 */
int
pin_output_end_attribs (pin_output_writer_t *wrp)
{
    return pin_output_content(wrp);
}

int
pin_output_text (pin_output_writer_t *wrp, const char *data, size_t len,
		 unsigned flags)
{
    if (pin_output_content(wrp) < 0)
	return -1;

    return pin_output_rc(wrp, PIN_OUTPUT_CALL(wrp, pof_text,
					      data, len, flags));
}

int
pin_output_comment (pin_output_writer_t *wrp, const char *data)
{
    if (pin_output_content(wrp) < 0)
	return -1;

    return pin_output_rc(wrp, PIN_OUTPUT_CALL(wrp, pof_comment, data));
}

int
pin_output_pi (pin_output_writer_t *wrp, const char *target,
	       const char *data)
{
    if (pin_output_content(wrp) < 0)
	return -1;

    return pin_output_rc(wrp, PIN_OUTPUT_CALL(wrp, pof_pi, target, data));
}

int
pin_output_close (pin_output_writer_t *wrp)
{
    if (wrp->pw_depth == 0)
	return pin_output_rc(wrp, -1); /* Nothing open */

    /* A close with no children gets no end_attribs */
    int rc = 0;
    if (wrp->pw_attribs_open && (pin_output_ns_fixup(wrp) < 0
				 || pin_output_pend_flush(wrp) < 0))
	rc = -1;
    wrp->pw_attribs_open = 0;
    wrp->pw_depth -= 1;

    size_t start = wrp->pw_offsets[wrp->pw_depth];
    const char *prefix = wrp->pw_names + start;
    const char *uri = prefix + strlen(prefix) + 1;
    const char *name = uri + strlen(uri) + 1;

    if (PIN_OUTPUT_CALL(wrp, pof_close, pin_output_names_get(prefix),
			pin_output_names_get(uri),
			pin_output_names_get(name)) < 0)
	rc = -1;

    /* Drop the element's names and its namespace declarations */
    wrp->pw_names_len = start;
    while (wrp->pw_ns_count > 0 && wrp->pw_ns[wrp->pw_ns_count - 1] >= start)
	wrp->pw_ns_count -= 1;

    return pin_output_rc(wrp, rc);
}

int
pin_output_finish (pin_output_writer_t *wrp)
{
    int rc = 0;

    /* Close anything left open, so the sink sees a balanced stream */
    while (wrp->pw_depth > 0) {
	if (pin_output_close(wrp) < 0)
	    rc = -1;
    }

    if (pin_output_rc(wrp, PIN_OUTPUT_CALL(wrp, pof_finish)) < 0)
	rc = -1;

    return rc;
}

void
pin_output_error (pin_output_writer_t *wrp, pin_output_severity_t sev,
		  const pin_output_loc_t *locp, const char *fmt, ...)
{
    char buf[2048];
    va_list vap;

    va_start(vap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, vap);
    va_end(vap);

    if (wrp->pw_sink.po_funcs && wrp->pw_sink.po_funcs->pof_error)
	wrp->pw_sink.po_funcs->pof_error(wrp->pw_sink.po_opaque, sev,
				       locp, buf);
    else
	fprintf(stderr, "%s\n", buf);
}

/*
 * The fan-out sink.  Each callback passes the event to every sink in
 * the list; the result is -1 if any of them fails.
 */
typedef struct pin_output_fanout_s {
    pin_output_t *pfo_sinks;	/* Sinks, in order */
    unsigned pfo_count;		/* Sinks in use */
    unsigned pfo_size;		/* Sinks allocated */
} pin_output_fanout_t;

/*
 * Hand the event on to every sink.  _pass is the callback's _PASS
 * list (its arguments after "opaque", with a leading comma).
 */
#define PIN_OUTPUT_FANOUT(_opaque, _fn, _pass)				\
    do {								\
	pin_output_fanout_t *_fop = (_opaque);				\
	int _rc = 0;							\
	for (unsigned _i = 0; _i < _fop->pfo_count; _i++) {		\
	    pin_output_t *_sp = &_fop->pfo_sinks[_i];			\
	    if (_sp->po_funcs && _sp->po_funcs->_fn				\
		    && _sp->po_funcs->_fn(_sp->po_opaque _pass) < 0)	\
		_rc = -1;						\
	}								\
	return _rc;							\
    } while (0)

static int
pin_output_fanout_start (PIN_OUTPUT_START_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_start, PIN_OUTPUT_START_PASS);
}

static int
pin_output_fanout_open (PIN_OUTPUT_OPEN_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_open, PIN_OUTPUT_OPEN_PASS);
}

static int
pin_output_fanout_ns (PIN_OUTPUT_NS_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_ns, PIN_OUTPUT_NS_PASS);
}

static int
pin_output_fanout_attrib (PIN_OUTPUT_ATTRIB_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_attrib, PIN_OUTPUT_ATTRIB_PASS);
}

static int
pin_output_fanout_attrib_raw (PIN_OUTPUT_ATTRIB_RAW_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_attrib_raw, PIN_OUTPUT_ATTRIB_RAW_PASS);
}

static int
pin_output_fanout_end_attribs (PIN_OUTPUT_END_ATTRIBS_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_end_attribs, PIN_OUTPUT_END_ATTRIBS_PASS);
}

static int
pin_output_fanout_text (PIN_OUTPUT_TEXT_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_text, PIN_OUTPUT_TEXT_PASS);
}

static int
pin_output_fanout_comment (PIN_OUTPUT_COMMENT_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_comment, PIN_OUTPUT_COMMENT_PASS);
}

static int
pin_output_fanout_pi (PIN_OUTPUT_PI_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_pi, PIN_OUTPUT_PI_PASS);
}

static int
pin_output_fanout_close (PIN_OUTPUT_CLOSE_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_close, PIN_OUTPUT_CLOSE_PASS);
}

static int
pin_output_fanout_finish (PIN_OUTPUT_FINISH_ARGS)
{
    PIN_OUTPUT_FANOUT(opaque, pof_finish, PIN_OUTPUT_FINISH_PASS);
}

/*
 * An error goes to every sink that takes errors; if none does, it
 * goes to stderr, so it is never lost.
 */
static void
pin_output_fanout_error (PIN_OUTPUT_ERROR_ARGS)
{
    pin_output_fanout_t *fop = opaque;
    int sent = 0;

    for (unsigned i = 0; i < fop->pfo_count; i++) {
	pin_output_t *sp = &fop->pfo_sinks[i];
	if (sp->po_funcs && sp->po_funcs->pof_error) {
	    sp->po_funcs->pof_error(sp->po_opaque PIN_OUTPUT_ERROR_PASS);
	    sent = 1;
	}
    }

    if (!sent)
	fprintf(stderr, "%s\n", msg);
}

static void
pin_output_fanout_free (PIN_OUTPUT_FREE_ARGS)
{
    pin_output_fanout_t *fop = opaque;

    if (fop == NULL)
	return;

    for (unsigned i = 0; i < fop->pfo_count; i++)
	pin_output_free(&fop->pfo_sinks[i]);

    free(fop->pfo_sinks);
    free(fop);
}

static const pin_output_funcs_t pin_output_fanout_funcs = {
    .pof_version     = PIN_OUTPUT_FUNCS_VERSION,
    .pof_name        = "fanout",
    .pof_start       = pin_output_fanout_start,
    .pof_open        = pin_output_fanout_open,
    .pof_ns          = pin_output_fanout_ns,
    .pof_attrib      = pin_output_fanout_attrib,
    .pof_attrib_raw  = pin_output_fanout_attrib_raw,
    .pof_end_attribs = pin_output_fanout_end_attribs,
    .pof_text        = pin_output_fanout_text,
    .pof_comment     = pin_output_fanout_comment,
    .pof_pi          = pin_output_fanout_pi,
    .pof_close       = pin_output_fanout_close,
    .pof_finish      = pin_output_fanout_finish,
    .pof_error       = pin_output_fanout_error,
    .pof_free        = pin_output_fanout_free,
};

int
pin_output_fanout_init (pin_output_t *sinkp)
{
    pin_output_fanout_t *fop = calloc(1, sizeof(*fop));
    if (fop == NULL)
	return -1;

    sinkp->po_funcs = &pin_output_fanout_funcs;
    sinkp->po_opaque = fop;
    return 0;
}

int
pin_output_fanout_add (pin_output_t *fanoutp, const pin_output_t *sinkp)
{
    if (fanoutp->po_funcs != &pin_output_fanout_funcs)
	return -1;

    pin_output_fanout_t *fop = fanoutp->po_opaque;

    if (fop->pfo_count + 1 > fop->pfo_size) {
	unsigned newsize = fop->pfo_size ? fop->pfo_size * 2 : 4;
	pin_output_t *np = realloc(fop->pfo_sinks, newsize * sizeof(*np));
	if (np == NULL)
	    return -1;

	fop->pfo_sinks = np;
	fop->pfo_size = newsize;
    }

    fop->pfo_sinks[fop->pfo_count] = *sinkp;
    fop->pfo_count += 1;
    return 0;
}

unsigned
pin_output_fanout_count (const pin_output_t *fanoutp)
{
    if (fanoutp->po_funcs != &pin_output_fanout_funcs)
	return 0;

    const pin_output_fanout_t *fop = fanoutp->po_opaque;
    return fop->pfo_count;
}

void
pin_output_stack_init (pin_output_stack_t *stackp)
{
    memset(stackp, 0, sizeof(*stackp));
}

/*
 * Pop (and clean up) every writer.  The stack doesn't own the sinks;
 * whoever pushed a sink frees it.
 */
void
pin_output_stack_cleanup (pin_output_stack_t *stackp)
{
    while (stackp->pos_depth > 0)
	pin_output_stack_pop(stackp);

    free(stackp->pos_writers);
    memset(stackp, 0, sizeof(*stackp));
}

/*
 * Push a writer for the sink.  The returned pointer is good until the
 * next push (the array can move).
 */
pin_output_writer_t *
pin_output_stack_push (pin_output_stack_t *stackp, const pin_output_t *sinkp)
{
    if (stackp->pos_depth + 1 > stackp->pos_size) {
	unsigned newsize = stackp->pos_size ? stackp->pos_size * 2 : 4;
	pin_output_writer_t *np = realloc(stackp->pos_writers,
					  newsize * sizeof(*np));
	if (np == NULL)
	    return NULL;

	stackp->pos_writers = np;
	stackp->pos_size = newsize;
    }

    pin_output_writer_t *wrp = &stackp->pos_writers[stackp->pos_depth];
    pin_output_writer_init(wrp, sinkp);
    stackp->pos_depth += 1;

    return wrp;
}

void
pin_output_stack_pop (pin_output_stack_t *stackp)
{
    if (stackp->pos_depth == 0)
	return;

    stackp->pos_depth -= 1;
    pin_output_writer_cleanup(&stackp->pos_writers[stackp->pos_depth]);
}
