/*
 * Copyright (c) 2006-2013, Juniper Networks, Inc.
 * All rights reserved.
 * This SOFTWARE is licensed under the LICENSE provided in the
 * ../Copyright file. By downloading, installing, copying, or otherwise
 * using the SOFTWARE, you agree to be bound by the terms of that
 * LICENSE.
 */

#include <ctype.h>		/* isalnum() */
#include <stdint.h>

/*
 * This is a should-not-occur error string if you ever see it, we've
 * done something wrong (but it beats a core dump).
 */
#define UNKNOWN_EXPR "<<<<slax error>>>>"

extern const char *slaxKeywordString[];
extern const char *slaxTokenNameFancy[];

/*
 * YYSTYPE defines our stack frame.  Since we're all about strings,
 * we use strings as a natural token stack element.
 */
#define YYSTYPE slax_string_t *	/* This is our bison stack frame */

/*
 * A namespace-prefix check that slaxCheckFunction() could not
 * resolve immediately, because the prefix might be bound by a
 * "ns" statement that appears later in the same block (e.g. in
 * "if z:this() { ns z = ...; }", where "z" is used in the "if"'s
 * own test but declared inside the block that follows it).  These
 * are queued and resolved once the enclosing element's "ns"
 * statements have all been parsed (slaxCheckPendingNs()).
 */
struct slax_pending_ns_s {
    struct slax_pending_ns_s *pns_next; /* Next pending check */
    char *pns_name;		/* Full "prefix:function" name */
    int pns_plen;		/* Length of the prefix within pns_name */
    int pns_line;		/* Line number where the name appeared */
};

/*
 * Our main data structure
 */
struct slax_data_s {
    int sd_errors;		/* Number of errors seen */
    FILE *sd_file;		/* File to read from */
    unsigned sd_flags;		/* Flags */
    unsigned sd_flags_next;	/* Flags for the next yylex call */
    int sd_parse;		/* Parsing mode (M_PARSE_*) */
    int sd_ttype;		/* Token type returned on next lexer call */
    int sd_last;		/* Last token type returned */
    int sd_ytype;		/* YANG argument type */
    char sd_filename[MAXPATHLEN]; /* Path of current file */
    int sd_line;		/* Line number */
    int sd_comment_line;	/* Line where the current comment started */
    int sd_comment_col;		/* Column where the current comment started */
    int sd_col;			/* Column number (of the token at sd_start) */
    int sd_line_offset;		/* Offset in sd_buf of start of sd_line */
    int sd_uline;		/* Line number of start of unterminated string */
    int sd_ucol;		/* Column number of start of unterminated string */
    int sd_start;		/* Next valid byte in sd_buf */
    int sd_cur;			/* Current byte in sd_buf */
    int sd_len;			/* Last valid byte in sd_buf (+1) */
    int sd_size;		/* Size of sd_buf */
    char *sd_buf;		/* Input buffer */
    xmlParserCtxtPtr sd_ctxt;	/* XML Parser context */
    xmlDocPtr sd_docp;		/* The XML document we are building */
    xmlNsPtr sd_xsl_ns;		/* Pointer to the XSL namespace */
    slax_string_t *sd_xpath;	/* Parsed XPath expression */
    slax_string_t *sd_ns;	/* Namespace stash */
    xmlNodePtr sd_nodep;	/* Node for looking up ternary expressions */
    xmlNodePtr sd_insert;	/* List of nodes to be inserted shortly */
    void *sd_opaque;		/* Additional opaque data */
    int16_t *sd_snapshot_stack;		/* Parser state stack, saved at each yylex */
    uint32_t sd_snapshot_stack_count;	/* Entries in sd_snapshot_stack[] */
    uint32_t sd_snapshot_stack_max;	/* Size of sd_snapshot_stack[] */
    struct slax_pending_ns_s *sd_pending_ns; /* Deferred prefix checks */
    int sd_attrib_depth;	/* Paren/bracket depth in an attribute value */
};

/* Flags for sd_flags */
#define SDF_EOF			(1<<0)	/* EOF seen */
#define SDF_NO_SLAX_KEYWORDS	(1<<1)	/* Do not allow slax keywords */
#define SDF_NO_XPATH_KEYWORDS	(1<<2)	/* Do not allow xpath keywords */
#define SDF_OPEN_COMMENT	(1<<3)	/* EOF with open comment */

#define SDF_JSON_KEYWORDS	(1<<4) /* Allow JSON keywords */
#define SDF_NO_TYPES		(1<<5) /* Do not decorate nodes w/ type info */
#define SDF_CLEAN_NAMES		(1<<6) /* Clean element names, if needed */
#define SDF_JSON_NO_MEMBERS	(1<<7) /* Don't use <member>s as json arrays */

#define SDF_SLSH_COMMENTS	(1<<8) /* Allow C++ style comments */
#define SDF_SLSH_OPEN		(1<<9) /* C++ style comments is open */
#define SDF_STRING		(1<<10) /* Parse a YANG string argument */
#define SDF_HANDLING_ATTRIB	(1<<11) /* Currently in attribute context */
#define SDF_DOTDOTDOT		(1<<12) /* Write build-sequence() as "..." */

#define SDF_NO_KEYWORDS (SDF_NO_SLAX_KEYWORDS | SDF_NO_XPATH_KEYWORDS)

/*
 * Two kinds of keywords: slax and xpath.  Slax keywords
 * are not valid inside xpath expressions, but xpath ones
 * are.  This leaves some obvious problems, but...
 */
#define SLAX_KEYWORDS_OFF() slax_data->sd_flags |= SDF_NO_SLAX_KEYWORDS
#define ALL_KEYWORDS_OFF() slax_data->sd_flags |= SDF_NO_KEYWORDS
#define ALL_KEYWORDS_ON()  slax_data->sd_flags &= ~SDF_NO_KEYWORDS

#define XPATH_KEYWORDS_ON() \
    slax_data->sd_flags = (SDF_NO_SLAX_KEYWORDS \
		| (slax_data->sd_flags & ~SDF_NO_XPATH_KEYWORDS))

#define SLAX_KEYWORDS_ALLOWED(_x) (!((_x)->sd_flags & SDF_NO_SLAX_KEYWORDS))
#define XPATH_KEYWORDS_ALLOWED(_x) (!((_x)->sd_flags & SDF_NO_XPATH_KEYWORDS))
#define JSON_KEYWORDS_ALLOWED(_x) ((_x)->sd_flags & SDF_JSON_KEYWORDS)

/**
 * Callback from bison when an error is detected.
 *
 * @param sdp main slax data structure
 * @param str error message
 * @param value stack entry from bison's lexical stack
 * @return zero
 */
int
slaxYyerror (slax_data_t *sdp, const char *str, slax_string_t *yylval,
	     int yystate, slax_string_t **vstack, slax_string_t **vtop);
#define yyerror2(slax_data, str) \
    slaxYyerror(slax_data, str, yylval, yystate, yyvs, yyvsp)
#ifdef HAVE_BISON30
#define yyerror(_data, _str) yyerror2(_data, _str)
#else
#define yyerror(_str) yyerror2(slax_data, _str)
#endif /* HAVE_BISON30 */

/*
 * Return a better class of error message
 */
char *
slaxExpectingError (slax_data_t *sdp, const char *token,
		    int yystate, int yychar);

/*
 * Report a clang-style diagnostic (file:line:col, severity, message,
 * echoed source line, caret, optional "consider" hint) against sdp's
 * current position (sd_filename/sd_line/sd_col, i.e. the most recently
 * lexed token).  'iserr' selects "error" (non-zero) vs "warning" (zero)
 * and, for an error, increments sd_errors the same way slaxYyerror does.
 */
int
#ifdef HAVE_PRINTFLIKE
__printflike(3, 4)
#endif /* HAVE_PRINTFLIKE */
slaxComplain (slax_data_t *sdp, int iserr, const char *fmt, ...);

/*
 * Record a "consider" (hint) line to be appended to the *next*
 * slaxComplain() call; see psu_complain_consider()'s doc comment.
 */
void
#ifdef HAVE_PRINTFLIKE
__printflike(2, 3)
#endif /* HAVE_PRINTFLIKE */
slaxComplainConsider (slax_data_t *sdp, const char *fmt, ...);

/**
 * Make a child node and assign it proper file/line number info.
 */
xmlNodePtr
slaxLexerAddChildLineNo (xmlParserCtxtPtr ctxt,
			 xmlNodePtr parent, xmlNodePtr cur);

/**
 * Add an item to the insert list
 *
 * @param sdp Main parsing data structure
 * @param nodep Node to add
 */
void
slaxAddInsert (slax_data_t *sdp, xmlNodePtr nodep);

/**
 * Add a child to the current node context
 *
 * @param sdp Main parsing data structure
 * @param parent Parent node (if NULL defaults to the context node)
 * @param nodep Child node
 */
xmlNodePtr
slaxLexerAddChild (slax_data_t *sdp, xmlNodePtr parent, xmlNodePtr nodep);

/**
 * Issue an error if the axis name is not valid
 *
 * @param sdp main slax data structure
 * @param axis name of the axis to check
 */
void
slaxCheckAxisName (slax_data_t *sdp, slax_string_t *axis);

/**
 * Lexer function called from bison's yyparse()
 *
 * We lexically analyze the input and return the token type to
 * bison's yyparse function, which we've renamed to slaxParse.
 *
 * @param sdp main slax data structure
 * @param yylvalp pointer to bison's lval (stack value)
 * @return token type
 */
int
slaxYylex (slax_data_t *sdp, YYSTYPE *yylvalp);

/*
 * Wrapper around slaxYylex() that first saves a copy of the parser's
 * state stack (yyss through yyssp) in sd_snapshot_stack[], so a syntax error
 * can work out which tokens would have been accepted.
 */
int
slaxYylexSnap (slax_data_t *sdp, YYSTYPE *yylvalp,
	       const int16_t *ss_base, const int16_t *ss_top);

/*
 * Turns off slaxYylexSnap()'s stack copy, so the "expected" list in
 * syntax errors falls back to looking at the error state alone
 */
extern int slaxParserSnapStack;

/*
 * We redefine yylex to give our parser a specific name, avoiding
 * conflicts with other yacc/bison based parsers.  It's only used
 * inside yyparse(), where yyss and yyssp are the state stack.
 */
#define yylex(sp, v) slaxYylexSnap(slax_data, sp, yyss, yyssp)

/* ----------------------------------------------------------------------
 * Functions exposed in slaxparser.y (no better place than here)
 */

/*
 * The bison-based parser's main function
 */
int
slaxParse (slax_data_t *);

/*
 * Return a human-readable name for a given token type
 */
const char *
slaxTokenName (int ttype);

/*
 * Expose YYTRANSLATE outside the bison file
 */
int
slaxTokenTranslate (int ttype);

/* ---------------------------------------------------------------------- */

/*
 * Is the given character valid inside bare word tokens (T_BARE)?
 */
static inline int
slaxIsBareChar (int ch)
{
    return (isalnum(ch) || (ch == ':') || (ch == '_') || (ch == '.')
	    || (ch == '-') || (ch & 0x80));
}

/*
 * Is the given character valid inside variable names (T_VAR)?
 */
static inline int
slaxIsVarChar (int ch)
{
    return (isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == ':');
}

/*
 * Fill the input buffer, shifting data forward if we need the room
 * and dynamically reallocating the buffer if we still need room.
 */
int
slaxGetInput (slax_data_t *sdp, int final);

int
slaxCheckUtf8 (slax_data_t *sdp);

int
slaxParseIsSlax (slax_data_t *sdp);

int
slaxParseIsXpath (slax_data_t *sdp);

/*
 * Set up the lexer's lookup tables
 */
void
slaxSetupLexer (void);
