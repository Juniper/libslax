/*
 * Copyright (c) 2016, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 *
 * Phil Shafer (phil@) June 2016
 *
 * Definitions common to the parser, storage, and processing of nodes.
 */

#ifndef LIBSLAX_NUS_COMMON_H
#define LIBSLAX_NUS_COMMON_H

#include <libback/back_data.h>

typedef uint32_t nus_source_flags_t; /* Flags for parser */
typedef uint8_t nus_depth_t;	/* Depth in the hierarchy */

#define NUS_DEPTH_MIN	1	/* Depth of top of tree (origin 1) */
#define NUS_DEPTH_MAX	254	/* Max depth of tree */

typedef uint16_t nus_node_flags_t; /* Flags for a node (PNF_*) */

/* Flags for nus_node_flags_t */
#define NNF_ATTRIBS_PRESENT	(1<<0) /* Attributes available */
#define NNF_ATTRIBS_EXTRACTED	(1<<1) /* Attributes aleady extracted */
#define NNF_FRAGMENT		(1<<2) /* A fragment's root, not the input's */
#define NNF_DATA_TYPE_SHIFT	3      /* Data type (BACK_DATA_TYPE_*) bits */
#define NNF_DATA_TYPE_MASK	(7<<NNF_DATA_TYPE_SHIFT)
#define NNF_DROP		(1<<6) /* Kept only to be read; not part
					* of the stored result */
#define NNF_NOESC		(1<<7) /* Text written unescaped
					* (disable-output-escaping) */

typedef uint8_t nus_node_type_t;	/* Type of node (NUS_TYPE_*) */
/* Type of XML nodes (for nus_node_type_t) */
#define NUS_TYPE_NONE	0	/* Unknown type */
#define NUS_TYPE_EOF	1	/* End of file */
#define NUS_TYPE_SKIP	2	/* Skip/ignored input */
#define NUS_TYPE_FAIL	3	/* Failure mode */
#define NUS_TYPE_ROOT	4	/* Root node (container); not "root element" */
/*
 * Stored text and attribute values are decoded (entities and
 * character references resolved); writers escape them.  TEXT is
 * generated text; UNESC is text from the input document.  As
 * tokens, TEXT is raw
 * (undecoded) input text and CDATA is a CDATA section's content.
 */
#define NUS_TYPE_TEXT	5	/* Text content (generated) */
#define NUS_TYPE_UNESC	6	/* Text content (input document) */
#define NUS_TYPE_OPEN	7	/* Open tag */
#define NUS_TYPE_CLOSE	8	/* Close tag */
#define NUS_TYPE_EMPTY	9	/* Empty tag */
#define NUS_TYPE_PI	10	/* Processing instruction */
#define NUS_TYPE_DTD	11	/* <!DTD> nonsense */
#define NUS_TYPE_COMMENT	12	/* Comment */
#define NUS_TYPE_ATSTR	13	/* All unparsed XML attributes (escaped) */
#define NUS_TYPE_ATTRIB	14	/* A single, parsed, decoded XML attribute */
#define NUS_TYPE_EOL_ATTRIB 15	/* Pseudo-type: end-of-list for attributes */
#define NUS_TYPE_EOL_EMPTY 16	/* PT: end-of-attributes on empty tag */
#define NUS_TYPE_NS	17	/* XML namespace */
#define NUS_TYPE_NSPREF	18	/* XML namespace */

#define NUS_TYPE_ELT	NUS_TYPE_OPEN
#define NUS_TYPE_CDATA	NUS_TYPE_UNESC	/* Cdata (<![CDATA[ ]]>) */

#define NUS_XMLNS_LEADER "xmlns"	/* String that starts namespace attributes */

typedef uint8_t nus_boolean_t;	/* Base boolean type */
typedef off_t nus_offset_t;	/* Offset in file or buffer */

/* Define opaque types for function prototypes */
struct nus_source_s; typedef struct nus_source_s nus_source_t;
struct nus_rstate_s; typedef struct nus_rstate_s nus_rstate_t;
struct nus_rule_s; typedef struct nus_rule_s nus_rule_t;
struct nus_node_s; typedef struct nus_node_s nus_node_t;
struct nus_workspace_s; typedef struct nus_workspace_s nus_workspace_t;

/* Used to test whether a byte is white space */
extern char nus_space_test[256];

/*
 * Whitespace in XML has a small, specific definition:
 *     (#x20 | #x9 | #xD | #xA)
 * We burn 256 bytes to make this a simple quick test because
 * we make this test a _huge_ number of times.
 */
static inline int
nus_isspace (int ch)
{
    return nus_space_test[ch & 0xff];
}

/*
 * Skip over whitespace.  This is an ambidextrous function, in
 * that it can move forward or backward, based on the "dir" parameter.
 * It returns a pointer to the first non-whitespace character.  If
 * the string is entirely whitespace, NULL is returned.
 */
static inline char *
nus_skipws (char *cp, unsigned len, int dir)
{
    char ch;

    for (ch = *cp; len-- > 0; ch = *cp) {
	if (!nus_isspace(ch) || ch == '\0')
	    return cp;
	cp += dir;
    }

    return NULL;
}

#endif /* LIBSLAX_NUS_COMMON_H */
