/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 */

/*
 * An XML tokenizer for a subset of XML.  Yes, it's subset.  It
 * doesn't parse any of the things I don't like, including the DTD
 * crap, includes, ignores, entities, CDATA, etc.  XML is about
 * concise, predictable, precise, extensible, machine-to-machine
 * communications.  These features are short-cuts for humans.  DTDs
 * were a mistake and should be rendered "obsolete".  The spec even
 * admits that "These simple rules may have complex interactions".
 * A pox on "<!"!!
 *
 * The benefit of ignoring those historical oddities is that it allows
 * us to build a small, high-speed parser.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdarg.h>
#include <unistd.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <assert.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>

#include <libpsu/psucommon.h>
#include <libpsu/psuerror.h>
#include <parrotdb/pacommon.h>
#include <libnus/nus_common.h>
#include <libnus/nus_source.h>

#define NUS_PI	"processing instruction"

#define NUS_BUFSIZ	8192	/* Default buffer size */
#define NUS_BUFSIZ_COPY_WHEN (NUS_BUFSIZ - 1024)
#define NUS_BUFSIZ_MIN	4096	/* Minimum space for reading data */
#define NUS_BUFSIZ_FAIL	512	/* Absolute minimum space for reading data */

/* This array is used by nus_isspace to find writespace bytes */
char nus_space_test[256]	= { [0x20] = 1, [0x09] = 1, [0x0d] = 1, [0x0a] = 1 };

void
nus_source_failure (nus_source_t *srcp, int errnum, const char *fmt, ...)
{
    va_list vap;

    va_start(vap, fmt);

    if (srcp) {
	if (srcp->nps_flags & NPSF_LINE_NO) {
	    fprintf(stderr, "%s:%u:(%u): ",
		    srcp->nps_filename ?: "input",
		    srcp->nps_lineno, srcp->nps_offset);
	} else {
	    fprintf(stderr, "%s:(%u): ",
		    srcp->nps_filename ?: "input", srcp->nps_offset);
	}
    }

    fprintf(stderr, "warning: ");
    vfprintf(stderr, fmt, vap);
    fprintf(stderr, "%s%s\n", (errnum > 0) ? ": " : "",
	    (errnum > 0) ? strerror(errnum) : "");
    fflush(stderr);

    va_end(vap);
}

/*
 * Open an nus_source_t for the given file descriptor.
 */
nus_source_t *
nus_source_create (int fd, nus_source_flags_t flags)
{
    nus_source_t *srcp;

    srcp = calloc(1, sizeof(*srcp));
    if (srcp != NULL) {
	srcp->nps_fd = fd;
	srcp->nps_flags = flags & ~NPSF_MMAP_INPUT;
	srcp->nps_lineno = 1;	/* Start on line 1 */

	/*
	 * The mmap flag asks us to try to mmap the file; if it fails,
	 * we fall back to normal behavior.
	 */
	if (flags & NPSF_MMAP_INPUT) {
	    struct stat st;

	    if (fstat(fd, &st) >= 0 && st.st_size > 0) {
		void *addr = mmap(NULL, st.st_size, PROT_READ, 0, fd, 0);
		if (addr) {
		    srcp->nps_flags |= NPSF_MMAP_INPUT | NPSF_NO_READ;
		    srcp->nps_bufp = srcp->nps_curp = addr;
		    srcp->nps_size = st.st_size;
		}
	    }
	}

	/* If needed, allocate an initial buffer */
	if (srcp->nps_bufp == NULL) {
	    srcp->nps_bufp = srcp->nps_curp = calloc(1, NUS_BUFSIZ);
	    if (srcp->nps_bufp != NULL)
		srcp->nps_size = NUS_BUFSIZ;
	}
    }

    return srcp;
}

/*
 * Open an nus_source_t for the given file.
 */
nus_source_t *
nus_source_open (const char *filename, nus_source_flags_t flags)
{
    int fd = open(filename, O_RDONLY);
    if (fd < 0) {
	psu_error(filename, 0, "%s", strerror(errno));
	return NULL;
    }

    nus_source_t *srcp;
    srcp = nus_source_create(fd, flags | NPSF_CLOSE_FD);
    if (srcp)
	srcp->nps_filename = strdup(filename);

    return srcp;
}

/*
 * Destroy an nus_source_t, releasing all resource, including the
 * file descriptor if NPSF_CLOSE_FD is set.  Any further referencing
 * of the nus_source_t is prohibited by law.
 */
void
nus_source_destroy (nus_source_t *srcp)
{
    if (srcp->nps_filename != NULL)
	free(srcp->nps_filename);

    if (srcp->nps_flags & NPSF_MMAP_INPUT) {
	if (srcp->nps_bufp != NULL)
	    munmap(srcp->nps_bufp, srcp->nps_size);
    } else {
	if (srcp->nps_bufp != NULL)
	    free(srcp->nps_bufp);
    }

    if (srcp->nps_flags & NPSF_CLOSE_FD)
	close(srcp->nps_fd);

    free(srcp);
}

/*
 * Decode one numeric character reference body ("#65" or "#x41",
 * without the '&' and ';') into UTF-8 at "out".  Returns the number
 * of bytes written, or 0 if the reference isn't a valid character.
 */
static size_t
nus_source_unescape_num (const char *cp, size_t len, char *out)
{
    unsigned long val = 0;
    unsigned base = 10;

    cp += 1;			/* Skip '#' */
    len -= 1;
    if (len > 0 && *cp == 'x') {
	base = 16;
	cp += 1;
	len -= 1;
    }

    if (len == 0)
	return 0;

    for (; len > 0; cp += 1, len -= 1) {
	int dig;

	if (*cp >= '0' && *cp <= '9')
	    dig = *cp - '0';
	else if (base == 16 && *cp >= 'a' && *cp <= 'f')
	    dig = *cp - 'a' + 10;
	else if (base == 16 && *cp >= 'A' && *cp <= 'F')
	    dig = *cp - 'A' + 10;
	else
	    return 0;

	val = val * base + dig;
	if (val > 0x10FFFF)
	    return 0;
    }

    if (val == 0 || (val >= 0xD800 && val <= 0xDFFF))
	return 0;

    if (val < 0x80) {
	out[0] = val;
	return 1;
    }

    if (val < 0x800) {
	out[0] = 0xC0 | (val >> 6);
	out[1] = 0x80 | (val & 0x3F);
	return 2;
    }

    if (val < 0x10000) {
	out[0] = 0xE0 | (val >> 12);
	out[1] = 0x80 | ((val >> 6) & 0x3F);
	out[2] = 0x80 | (val & 0x3F);
	return 3;
    }

    out[0] = 0xF0 | (val >> 18);
    out[1] = 0x80 | ((val >> 12) & 0x3F);
    out[2] = 0x80 | ((val >> 6) & 0x3F);
    out[3] = 0x80 | (val & 0x3F);
    return 4;
}

/*
 * Unescape XML text data in place, decoding the predefined entities
 * and numeric character references.  The decoded form is never
 * longer than the reference, so the data only shrinks.  An entity we
 * can't decode is reported and left as written.  Returns the new
 * length.  "srcp" (for error reporting) may be NULL.
 */
size_t
nus_source_unescape (nus_source_t *srcp, char *start, unsigned len)
{
    /* First byte is the unescaped form; the rest is the entity name */
    static const char *entities[] = {
	"&amp", "<lt", ">gt", "'apos", "\"quot", NULL
    };

    char *rp = start, *wp = start, *endp = start + len;

    while (rp < endp) {
	if (*rp != '&') {
	    *wp = *rp;
	    wp += 1;
	    rp += 1;
	    continue;
	}

	char *name = rp + 1;
	char *semi = psu_memchr(name, ';', endp - name);
	size_t nlen = semi ? (size_t) (semi - name) : 0;
	char ubuf[4];
	size_t ulen = 0;

	if (nlen > 0 && *name == '#') {
	    ulen = nus_source_unescape_num(name, nlen, ubuf);

	} else if (nlen > 0) {
	    for (const char **ep = entities; *ep; ep++) {
		if (strlen(*ep + 1) == nlen
			&& memcmp(*ep + 1, name, nlen) == 0) {
		    ubuf[0] = **ep;
		    ulen = 1;
		    break;
		}
	    }
	}

	if (ulen == 0) {
	    /* Leave the broken entity as written */
	    nus_source_failure(srcp, 0, "could not decode entity: '%.*s'",
			       (int) (semi ? semi + 1 - rp : endp - rp), rp);
	    *wp = *rp;
	    wp += 1;
	    rp += 1;
	    continue;
	}

	memcpy(wp, ubuf, ulen);
	wp += ulen;
	rp = semi + 1;
    }

    return wp - start;
}

static void
nus_source_move_curp (nus_source_t *srcp, char *newp)
{
    char *cp = srcp->nps_curp;

    srcp->nps_offset += newp - cp;
    if (srcp->nps_flags & NPSF_LINE_NO) {
	while (cp < newp) {
	    cp = psu_memchr(cp, '\n', newp - cp);
	    if (cp == NULL)
		break;
	    srcp->nps_lineno += 1;
	    cp += 1;
	}
    }

    srcp->nps_curp = newp;
}

/*
 * Read some input data from the source.  If min is non-zero, it's the
 * minimum number of bytes we'd like to see.
 */
static int
nus_source_read (nus_source_t *srcp, int min)
{
    if (srcp->nps_flags & (NPSF_NO_READ | NPSF_EOF_SEEN))
	return -1;

    unsigned seen = srcp->nps_curp - srcp->nps_bufp;
    unsigned left = srcp->nps_len - seen;

    if (left == 0) {
	/* If we've consumed all data, reset it to initial state */
	srcp->nps_curp = srcp->nps_bufp; /* Reset curp */
	srcp->nps_len = 0;

    } else if (left > 0 && seen > NUS_BUFSIZ_COPY_WHEN) {
	/*
	 * If we've got data left to copy and we're close to the end,
	 * copy it.
	 */
	memcpy(srcp->nps_bufp, srcp->nps_curp, left);
	srcp->nps_len = left;
	srcp->nps_curp = srcp->nps_bufp;
    }

    seen = srcp->nps_curp - srcp->nps_bufp; /* Refresh 'seen' */

    /* If there's not enough room, expand the buffer */
    nus_offset_t space = srcp->nps_size - srcp->nps_len;
    if (space < NUS_BUFSIZ_MIN) {
	unsigned size = srcp->nps_size << 1; /* Double the buffer size */
	char *cp = realloc(srcp->nps_bufp, size);
	if (cp != NULL) {
	    /* Record new buffer pointer values */
	    srcp->nps_size = size;
	    srcp->nps_curp = cp + seen;
	    srcp->nps_bufp = cp;

	} else if (srcp->nps_size - seen < NUS_BUFSIZ_FAIL)
	    return -1;		/* Not enough room to bother reading */
    }

    /*
     * Read as much data as we can, remembering that we may have existing
     * data already in the buffer.  The first 'nps_len' bytes are precious.
     */
    int rc = read(srcp->nps_fd, srcp->nps_bufp + srcp->nps_len,
		  srcp->nps_size - srcp->nps_len);
    if (rc <= 0) {
	srcp->nps_flags |= NPSF_EOF_SEEN;
	return -1;
    }

    srcp->nps_len += rc;

    return (rc >= min);
}

static inline nus_offset_t
nus_source_offset (nus_source_t *srcp)
{
    return srcp->nps_curp - srcp->nps_bufp;
}

static inline nus_offset_t
nus_source_left (nus_source_t *srcp)
{
    nus_offset_t seen = srcp->nps_curp - srcp->nps_bufp;
    return srcp->nps_len - seen;
}

static inline nus_offset_t
nus_source_avail (nus_source_t *srcp, nus_offset_t min)
{
    nus_offset_t left = nus_source_left(srcp);

    if (left >= min)
	return left;

    return nus_source_read(srcp, min);
}

static nus_offset_t
nus_source_find (nus_source_t *srcp, int ch, nus_offset_t offset)
{
    char *cur;

    for (;;) {
	if (offset >= srcp->nps_len) {
	    if (nus_source_read(srcp, 0) < 0)
		return -1;
	    offset = nus_source_offset(srcp); /* Recalculate our offset */
	}

	cur = psu_memchr(srcp->nps_bufp + offset, ch, srcp->nps_len - offset);
	if (cur != NULL) {
	    /* We've found it; return the offset */
	    return cur - srcp->nps_bufp;
	}

	offset = srcp->nps_len;
    }
}

/*
 * Deal with comments.
 *
 * XXX We don't enforce the XML prohibition on the use of "--" within
 * comments.  It makes no sense and is really just a CLR (crummy
 * little rule).  But we should check this if NPSF_VALIDATE is set.
 */
static nus_node_type_t
nus_source_token_comment (nus_source_t *srcp, char **datap,
			char **restp UNUSED)
{
    const int SKIP_LEN = 4;	/* strlen("<!--") */
    char *dp, *cp;
    nus_offset_t off;

    if (nus_source_avail(srcp, SKIP_LEN) <= 0) {
	/* Failure; premature EOF */
	nus_source_failure(srcp, 0, "premature end-of-file: comment");
	return NUS_TYPE_FAIL;
    }

    off = nus_source_offset(srcp) + SKIP_LEN; /* Skip "<!--" */

    for (;;) {
	off = nus_source_find(srcp, '>', off);
	if (off < 0) {
	    nus_source_failure(srcp, 0, "missing termination of comment");
	    return NUS_TYPE_FAIL;
	}

	cp = &srcp->nps_bufp[off];
	if (cp[-1] == '-' && cp[-2] == '-')
	    break;

	off += 1;
    }

    dp = srcp->nps_curp + SKIP_LEN;
    cp[-2] = '\0';		/* 2 for "--" */
    nus_source_move_curp(srcp, cp + 1);

    if (srcp->nps_flags & NPSF_IGNORE_COMMENTS)
	return NUS_TYPE_SKIP;

    if (srcp->nps_flags & NPSF_TRIM_WS) {
	cp -= 2;			/* 2 for "--" */
	dp = nus_skipws(dp, cp - dp, 1); /* Trim leading ws */
	if (dp != NULL) {
	    cp -= 1;
	    cp = nus_skipws(cp, cp - dp, -1); /* Trim trailing ws */
	    if (cp != NULL)
		*++cp = '\0';
	}
    }

    *datap = dp;

    return NUS_TYPE_COMMENT;
}

/*
 * Look for the terminating bit of a "<!DOCTYPE name [ ]>".  Returns a
 * pointer to the tailing '>' character.  Note that the spec allows
 * whitespace between the "]" and the ">", which makes no sense.
 */
static char *
nus_source_find_brklt1 (nus_source_t *srcp, nus_offset_t off)
{
    char *cp, *wp;

    for (;;) {
	off = nus_source_find(srcp, '>', off);
	if (off < 0)
	    return NULL;

	cp = &srcp->nps_bufp[off];
	wp = cp - 1;
	wp = nus_skipws(wp, wp - srcp->nps_bufp, -1); /* Trim trailing ws */
	if (wp != NULL)
	    cp = wp + 1;


	if (cp[-1] == ']')
	    return cp;

	off += 1;
    }
}

/*
 * Look for the terminating bit of a "<![CDATA[ ]]>".  Returns a pointer
 * to the tailing '>' character.  Note that the spec does not allow
 * any whitespace between the "]]>" characters, nor between the opening
 * characters.
 */
static char *
nus_source_find_brklt2 (nus_source_t *srcp, nus_offset_t off)
{
    char *cp;

    for (;;) {
	off = nus_source_find(srcp, '>', off);
	if (off < 0)
	    return NULL;

	cp = &srcp->nps_bufp[off];
	if (cp[-1] == ']' && cp[-2] == ']')
	    return cp;

	off += 1;
    }
}

/*
 * DTDs are evil.  We don't support them.  But we need to parse them
 * enough to ignore them, which is not as easy as one would hope.  The
 * twisty little rules are oddly different for each little featurette.
 * You are likely to be eaten by a grue.
 */
static nus_node_type_t
nus_source_token_dtd (nus_source_t *srcp, char **datap, char **restp)
{
    nus_offset_t off = nus_source_find(srcp, '>', nus_source_offset(srcp));
    if (off < 0) {
	nus_source_failure(srcp, 0, "missing termination of dtd tag");
	return NUS_TYPE_FAIL;
    }

    char *dp = srcp->nps_curp + 2; /* 2 for "<!" */
    char *cp = &srcp->nps_bufp[off];

    /*
     * Find the attributes, but don't bother parsing them.  Trim whitespace.
     */
    char *rp = psu_memchr(dp, ' ', cp + 1 - dp);
    if (rp != NULL) {
	*rp++ = '\0';
	rp = nus_skipws(rp, cp + 1 - rp, 1);
	if (rp != NULL && *rp == '\0')
	    rp = NULL;
	else if (strcmp(dp, "DOCTYPE") == 0) {
	    /*
	     * <!DOCTYPE> is it's own little bit of hell.  We need to handle
	     * the case where an internal DTD appears as a chunk of XML
	     * with the <!DOCTYPE> tag.  Nested tags.  How wonderful.
	     */
	    char *xp = psu_memchr(rp, ' ', cp + 1 - rp);
	    if (xp != NULL) {
		xp = nus_skipws(xp, strlen(xp), 1);
		if (xp) {
		    char *zp = psu_memchr(xp, ' ', cp + 1 - xp);
		    if (xp[0] == '[' || (zp != NULL && zp[1] == '[')) {
			/*
			 * Bad news!  The input has an internal DTD, which
			 * means finding the ">" wasn't enough.  We need to
			 * find the terminating "]>".  For details:
			 * https://www.w3.org/TR/xml/#NT-intSubset
			 */
			cp = nus_source_find_brklt1(srcp, xp - srcp->nps_bufp);
		    }
		}
	    }
	}
    }

    *cp++ = '\0';		/* Whack the '>' */
    nus_source_move_curp(srcp, cp); /* Save as next starting point */

    if (srcp->nps_flags & NPSF_IGNORE_DTD)
	return NUS_TYPE_SKIP;

    *datap = dp;
    *restp = rp;

    return NUS_TYPE_DTD;
}

/*
 * Handle the case where we see "<![".  Don't panic.  We're mostly
 * ignoring these bits of fluff, but we do handle CDATA, because
 * it's fairly trivial.
 */
static nus_node_type_t
nus_source_token_bracket (nus_source_t *srcp, char **datap UNUSED,
			char **restp UNUSED)
{
    if (nus_source_avail(srcp, 4) <= 0) {
	/* Failure; premature EOF */
	nus_source_failure(srcp, 0, "premature end-of-file: bracket");
	return NUS_TYPE_FAIL;
    }

    char *dp = srcp->nps_curp;
    int cdata = (strncmp(dp, "<![CDATA[", 9) == 0);
    dp += 9;

    nus_offset_t off = nus_source_offset(srcp) + 3; /* Skip "<![" */
    char *cp = nus_source_find_brklt2(srcp, off);
    if (cp == NULL) {
	nus_source_failure(srcp, 0, "premature end-of-file: bracket");
	return NUS_TYPE_FAIL;
    }

    cp[-2] = '\0';
    nus_source_move_curp(srcp, cp + 1);

    if (cdata) {
	*datap = dp;
	*restp = cp - 2;
	return NUS_TYPE_CDATA;
    }

    return NUS_TYPE_SKIP;
}

/*
 * XML magical happenings!!  Unfortunately, the XML spec create an
 * annoyingly complex set of features.  The most common is the comment
 * (<!-- comment -->) but there are also <!DOCTYPE>, <!ELEMENT>,
 * <!ATTLIST>, <![IGNORE[]]>, <![INCLUDE[]]>, and everyone's favorite,
 * <!ENTITY>.  Don't get me started....
 *
 * Fortunately, most of these can be (read: will be) ignored (for now).
 * And since they are chiefly targeted as human writers and IMHO
 * humans should never need to write XML content, we're really
 * not losing anything.
 */
static nus_node_type_t
nus_source_token_magic (nus_source_t *srcp, char **datap,
		      char **restp)
{
    if (nus_source_avail(srcp, 4) <= 0) {
	/* Failure; premature EOF */
	nus_source_failure(srcp, 0, "premature end-of-file: xml");
	return NUS_TYPE_FAIL;

    } else if (srcp->nps_curp[2] == '-' && srcp->nps_curp[3] == '-') {
	/* Comment tag */
	return nus_source_token_comment(srcp, datap, restp);

    } else if (srcp->nps_curp[2] == '[') {
	/* 'bracket' == '<![xxx]]>'.  We ignore the conents */
	return nus_source_token_bracket(srcp, datap, restp);

    } else if (isalpha((int) srcp->nps_curp[2])) {
	/* <!XXX> tag */
	return nus_source_token_dtd(srcp, datap, restp);

    } else {
	nus_source_failure(srcp, 0, "unhandled xml magic");
	return NUS_TYPE_FAIL;
    }
}

static nus_node_type_t
nus_source_token_pi (nus_source_t *srcp, char **datap,
		   char **restp)
{
    if (nus_source_avail(srcp, 4) <= 0) {
	/* Failure; premature EOF */
	nus_source_failure(srcp, 0, "premature end-of-file: " NUS_PI);
	return NUS_TYPE_FAIL;
    }

    nus_offset_t off = nus_source_find(srcp, '>', nus_source_offset(srcp));
    if (off < 0) {
	nus_source_failure(srcp, 0, "missing termination of " NUS_PI);
	return NUS_TYPE_FAIL;
    }

    char *dp = srcp->nps_curp + 2;
    char *cp = &srcp->nps_bufp[off];
    char *ep = cp;

    if (ep < dp + 2 || ep[-1] != '?') {
	nus_source_failure(srcp, 0, "invalid termination of " NUS_PI);
	return NUS_TYPE_FAIL;
    }

    *--ep = '\0';		/* Whach the '?' */
    *cp++ = '\0';		/* Whack the '>' */
    nus_source_move_curp(srcp, cp); /* Save as next starting point */

    /* Should not be any sort of whitespace before the target, but .. */
    dp = nus_skipws(dp, ep - dp, 1);
    if (dp == NULL) {
	nus_source_failure(srcp, 0, "invalid target of " NUS_PI);
	return NUS_TYPE_FAIL;
    }

    /*
     * Find the attributes, but don't bother parsing them.  Trim whitespace.
     */
    char *rp = psu_memchr(dp, ' ', ep - dp);
    if (rp != NULL) {
	*rp++ = '\0';
	rp = nus_skipws(rp, ep - rp, 1);
	if (rp != NULL && *rp == '\0')
	    rp = NULL;
    }

    *datap = dp;
    *restp = rp;

    return NUS_TYPE_PI;
}

static nus_node_type_t
nus_source_token_open (nus_source_t *srcp, char **datap, char **restp)
{
    nus_node_type_t token = NUS_TYPE_OPEN;

    nus_offset_t off = nus_source_find(srcp, '>', nus_source_offset(srcp));
    if (off < 0) {
	nus_source_failure(srcp, 0, "missing termination of open tag");
	return NUS_TYPE_FAIL;
    }

    char *dp = srcp->nps_curp + 1;
    char *cp = &srcp->nps_bufp[off];

    if (dp < cp && cp[-1] == '/') { /* Spec says no space between "/>" */
	token = NUS_TYPE_EMPTY;
	cp[-1] = '\0';		/* Back up over '/' */
    }

    *cp++ = '\0';		/* Whack the '>' */
    nus_source_move_curp(srcp, cp); /* Save as next starting point */

    /*
     * Find the attributes, but don't bother parsing them.  Trim whitespace.
     */
    char *rp = psu_memchr(dp, ' ', cp - dp);
    if (rp != NULL) {
	*rp++ = '\0';
	rp = nus_skipws(rp, cp - rp, 1);
	if (rp != NULL && *rp == '\0')
	    rp = NULL;
    }

    *datap = dp;
    *restp = rp;

    return token;
}

static nus_node_type_t
nus_source_token_close (nus_source_t *srcp, char **datap)
{
    nus_offset_t off = nus_source_find(srcp, '>', nus_source_offset(srcp));
    if (off < 0) {
	nus_source_failure(srcp, 0, "missing termination of close tag");
	return NUS_TYPE_FAIL;
    }

    char *dp = srcp->nps_curp + 2; /* Skip "</" */
    char *cp = &srcp->nps_bufp[off];
    *cp++ = '\0';		/* Whack the '>' */
    nus_source_move_curp(srcp, cp); /* Save as next starting point */

    *datap = dp;

    return NUS_TYPE_CLOSE;
}

static nus_node_type_t
nus_source_token_text (nus_source_t *srcp, char **datap, char **restp)
{
    nus_offset_t off = nus_source_find(srcp, '<', nus_source_offset(srcp));
    if (off < 0) {
	nus_offset_t left = nus_source_left(srcp);
	if (left == 0) {
	    nus_source_failure(srcp, 0, "missing termination of text");
	    return NUS_TYPE_FAIL;
	}

	off = srcp->nps_len;
    }

    /*
     * We can't NUL-terminate our strings, so we use 'restp' to return
     * the end-of-string marker.
     */
    char *dp = srcp->nps_curp;
    char *cp = &srcp->nps_bufp[off];
    nus_source_move_curp(srcp, cp); /* Save as next starting point */

    if (srcp->nps_flags & NPSF_TRIM_WS) {
	dp = nus_skipws(dp, cp - dp, 1); /* Trim leading ws */
	if (dp == NULL)			/* Nothing but ws */
	    cp = NULL;
	else {
	    char *wp = cp - 1;
	    wp = nus_skipws(wp, wp - dp, -1); /* Trim trailing ws */
	    if (wp != NULL)
		cp = wp + 1;
	}
    }

    *datap = dp;
    *restp = cp;		/* Restp is the end of text */

    return NUS_TYPE_TEXT;
}

static void
nus_source_ignorews (nus_source_t *srcp)
{
    nus_offset_t off = nus_source_offset(srcp); /* Starting point */
    char *cp;

    for (cp = &srcp->nps_bufp[off]; nus_isspace(*cp); cp++, off++) {
	if (off >= srcp->nps_len) {
	    if (nus_source_read(srcp, 0) < 0)
		return;
	    cp = &srcp->nps_bufp[off]; /* Refresh */
	}
    }

    if (*cp != '<')
	return;

    nus_source_move_curp(srcp, cp);	/* Skip over whitespace */
}


/*
 * Parse the next token.  This is really the main entry point of the
 * parsing functions, functioning as a "pull" parser.
 */
nus_node_type_t
nus_source_next_token (nus_source_t *srcp, char **datap, char **restp)
{
    nus_node_type_t token;

    for (;;) {
	*datap = *restp = NULL;	/* Clear pointers */

	if (srcp->nps_last != NUS_TYPE_TEXT
	    && (srcp->nps_flags & NPSF_IGNORE_WS)) {
	    /* Look for the next non-space character; if it's '<', we skip */
	    nus_source_ignorews(srcp);
	}

	/* If we don't have data, go get some data */
	if (nus_source_left(srcp) == 0) {
	    if (nus_source_read(srcp, 0) < 0)
		return NUS_TYPE_EOF;
	}

	if (srcp->nps_curp[0] != '<') {
	    /* Text data */
	    token = nus_source_token_text(srcp, datap, restp);

	    /* If there's no real text data, then we've assumably trimmed it */
	    if (*datap == NULL || *datap == *restp)
		continue;

	} else if (nus_source_avail(srcp, 2) <= 0) {
	    /* Failure; premature EOF */
	    nus_source_failure(srcp, 0, "premature end-of-file: open-tag");
	    token = NUS_TYPE_EOF;

	} else if (srcp->nps_curp[1] == '/') {
	    /* Close tag */
	    token = nus_source_token_close(srcp, datap);

	} else if (srcp->nps_curp[1] == '!') {
	    token = nus_source_token_magic(srcp, datap, restp);
	    
	} else if (srcp->nps_curp[1] == '?') {
	    /* Processing instruction */
	    token = nus_source_token_pi(srcp, datap, restp);
	} else {
	    /* Open tag */
	    token = nus_source_token_open(srcp, datap, restp);
	}

	/*
	 * If the parsing functions returned NUS_TYPE_SKIP then they
	 * properly parsed something that we just don't care about.
	 * Mostly this is from the various PPSF_IGNORE* flags, but
	 * sometimes it's just from apathy.  Regardless, we repeat the
	 * loop, and hoping to find something meaningful.
	 */
	if (token != NUS_TYPE_SKIP)
	    break;
    }

    srcp->nps_last = token;
    return token;
}
