/*
 * Summary: internal data structures, constants and functions
 * Description: Internal data structures, constants and functions used
 *              by the XSLT engine.
 *              They are not part of the API or ABI, i.e. they can change
 *              without prior notice, use carefully.
 *
 * Copy: See Copyright for the status of this software.
 *
 * Author: Daniel Veillard
 */

#ifndef __XML_XSLT_INTERNALS_H__
#define __XML_XSLT_INTERNALS_H__

#include <libxml/tree.h>
#include <libxml/hash.h>
#include <libxml/xpath.h>
#include <libxml/xmlerror.h>
#include <libxml/dict.h>
#include <libxml/xmlstring.h>
#include <libpsu/psufile.h>
#include <libxslt/xslt.h>
#include "xsltexports.h"
#include "numbersInternals.h"

#ifdef __cplusplus
extern "C" {
#endif

/* #define XSLT_DEBUG_PROFILE_CACHE */

/**
 * XSLT_IS_TEXT_NODE:
 *
 * check if the argument is a text node
 */
#define XSLT_IS_TEXT_NODE(n)                  \
    ((n != NULL)                              \
     && ((xmlNodeGetType(n) == XML_TEXT_NODE) \
         || (xmlNodeGetType(n) == XML_CDATA_SECTION_NODE)))

/**
 * XSLT_MARK_RES_TREE_FRAG:
 *
 * internal macro to set up tree fragments
 */
#define XSLT_MARK_RES_TREE_FRAG(n)      \
    xmlNodeSetNameRaw((xmlNodePtr) (n), \
                      xmlStrdup(xmlCharConstFromChar(" fake node libxslt")));

/**
 * XSLT_IS_RES_TREE_FRAG:
 *
 * internal macro to test tree fragments
 */
#define XSLT_IS_RES_TREE_FRAG(n)                                            \
    ((n != NULL) && (xmlNodeGetType((xmlNodePtr) (n)) == XML_DOCUMENT_NODE) \
     && (xmlNodeGetName((xmlNodePtr) (n)) != NULL)                          \
     && (xmlNodeGetName((xmlNodePtr) (n))[0] == ' '))

/**
 * XSLT_REFACTORED_KEYCOMP:
 *
 * Internal define to enable on-demand xsl:key computation.
 * That's the only mode now but the define is kept for compatibility
 */
#define XSLT_REFACTORED_KEYCOMP

/**
 * XSLT_FAST_IF:
 *
 * Internal define to enable usage of xmlXPathCompiledEvalToBoolean()
 * for XSLT "tests"; e.g. in <xsl:if test="/foo/bar">
 */
#define XSLT_FAST_IF

/**
 * XSLT_REFACTORED_VARS:
 *
 * Internal define to enable the refactored variable part of libxslt
 */
#define XSLT_REFACTORED_VARS

/**
 * XSLT_REFACTORED_MANDATORY_VERSION:
 *
 * TODO: Currently disabled to surpress regression test failures, since
 *  the old behaviour was that a missing version attribute
 *  produced a only a warning and not an error, which was incerrect.
 *  So the regression tests need to be fixed if this is enabled.
 */
/* #define XSLT_REFACTORED_MANDATORY_VERSION */

/**
 * XSLT_MAX_SORT:
 *
 * Max number of specified xsl:sort on an element.
 */
#define XSLT_MAX_SORT 15

/**
 * XSLT_PAT_NO_PRIORITY:
 *
 * Specific value for pattern without priority expressed.
 */
#define XSLT_PAT_NO_PRIORITY -12345789

/**
 * xsltRuntimeExtra:
 *
 * Extra information added to the transformation context.
 */
typedef struct _xsltRuntimeExtra xsltRuntimeExtra;
typedef xsltRuntimeExtra *xsltRuntimeExtraPtr;
struct _xsltRuntimeExtra {
    void *info;             /* pointer to the extra data */
    xmlFreeFunc deallocate; /* pointer to the deallocation routine */
    union {                 /* dual-purpose field */
        void *ptr;          /* data not needing deallocation */
        int ival;           /* integer value storage */
    } val;
};

/**
 * XSLT_RUNTIME_EXTRA_LST:
 * @ctxt: the transformation context
 * @nr: the index
 *
 * Macro used to access extra information stored in the context
 */
#define XSLT_RUNTIME_EXTRA_LST(ctxt, nr) (ctxt)->extras[(nr)].info
/**
 * XSLT_RUNTIME_EXTRA_FREE:
 * @ctxt: the transformation context
 * @nr: the index
 *
 * Macro used to free extra information stored in the context
 */
#define XSLT_RUNTIME_EXTRA_FREE(ctxt, nr) (ctxt)->extras[(nr)].deallocate
/**
 * XSLT_RUNTIME_EXTRA:
 * @ctxt: the transformation context
 * @nr: the index
 *
 * Macro used to define extra information stored in the context
 */
#define XSLT_RUNTIME_EXTRA(ctxt, nr, typ) (ctxt)->extras[(nr)].val.typ

/**
 * xsltTemplate:
 *
 * The in-memory structure corresponding to an XSLT Template.
 */
typedef struct _xsltTemplate xsltTemplate;
typedef xsltTemplate *xsltTemplatePtr;
struct _xsltTemplate {
    struct _xsltTemplate *next;    /* chained list sorted by priority */
    struct _xsltStylesheet *style; /* the containing stylesheet */
    xmlChar *match;                /* the matching string */
    float priority;         /* as given from the stylesheet, not computed */
    const xmlChar *name;    /* the local part of the name QName */
    const xmlChar *nameURI; /* the URI part of the name QName */
    const xmlChar *mode;    /* the local part of the mode QName */
    const xmlChar *modeURI; /* the URI part of the mode QName */
    xmlNodePtr content;     /* the template replacement value */
    xmlNodePtr elem;        /* the source element */

    /*
    * TODO: @inheritedNsNr and @inheritedNs won't be used in the
    *  refactored code.
    */
    int inheritedNsNr;     /* number of inherited namespaces */
    xmlNsPtr *inheritedNs; /* inherited non-excluded namespaces */

    /* Profiling information */
    int nbCalls;        /* the number of time the template was called */
    unsigned long time; /* the time spent in this template */
    void *params;       /* xsl:param instructions */

    int templNr;                     /* Nb of templates in the stack */
    int templMax;                    /* Size of the templtes stack */
    xsltTemplatePtr *templCalledTab; /* templates called */
    int *templCountTab;              /* .. and how often */

    /* Conflict resolution */
    int position;
};

/**
 * xsltDecimalFormat:
 *
 * Data structure of decimal-format.
 */
typedef struct _xsltDecimalFormat xsltDecimalFormat;
typedef xsltDecimalFormat *xsltDecimalFormatPtr;
struct _xsltDecimalFormat {
    struct _xsltDecimalFormat *next; /* chained list */
    xmlChar *name;
    /* Used for interpretation of pattern */
    xmlChar *digit;
    xmlChar *patternSeparator;
    /* May appear in result */
    xmlChar *minusSign;
    xmlChar *infinity;
    xmlChar *noNumber; /* Not-a-number */
    /* Used for interpretation of pattern and may appear in result */
    xmlChar *decimalPoint;
    xmlChar *grouping;
    xmlChar *percent;
    xmlChar *permille;
    xmlChar *zeroDigit;
    const xmlChar *nsUri;
};

/**
 * xsltDocument:
 *
 * Data structure associated to a parsed document.
 */
typedef struct _xsltDocument xsltDocument;
typedef xsltDocument *xsltDocumentPtr;
struct _xsltDocument {
    struct _xsltDocument *next;     /* documents are kept in a chained list */
    int main;                       /* is this the main document */
    xmlDocPtr doc;                  /* the parsed document */
    void *keys;                     /* key tables storage */
    struct _xsltDocument *includes; /* subsidiary includes */
    int preproc;                    /* pre-processing already done */
    int nbKeysComputed;
    psu_file_stamp_t stamp;         /* file state when read; NONE = never recheck */
};

/**
 * xsltKeyDef:
 *
 * Representation of an xsl:key.
 */
typedef struct _xsltKeyDef xsltKeyDef;
typedef xsltKeyDef *xsltKeyDefPtr;
struct _xsltKeyDef {
    struct _xsltKeyDef *next;
    xmlNodePtr inst;
    xmlChar *name;
    xmlChar *nameURI;
    xmlChar *match;
    xmlChar *use;
    xmlXPathCompExprPtr comp;
    xmlXPathCompExprPtr usecomp;
    xmlNsPtr *nsList; /* the namespaces in scope */
    int nsNr;         /* the number of namespaces in scope */
};

/**
 * xsltKeyTable:
 *
 * Holds the computed keys for key definitions of the same QName.
 * Is owned by an xsltDocument.
 */
typedef struct _xsltKeyTable xsltKeyTable;
typedef xsltKeyTable *xsltKeyTablePtr;
struct _xsltKeyTable {
    struct _xsltKeyTable *next;
    xmlChar *name;
    xmlChar *nameURI;
    xmlHashTablePtr keys;
};

/*
 * The in-memory structure corresponding to an XSLT Stylesheet.
 * NOTE: most of the content is simply linked from the doc tree
 *       structure, no specific allocation is made.
 */
typedef struct _xsltStylesheet xsltStylesheet;
typedef xsltStylesheet *xsltStylesheetPtr;

typedef struct _xsltTransformContext xsltTransformContext;
typedef xsltTransformContext *xsltTransformContextPtr;

/**
 * xsltElemPreComp:
 *
 * The in-memory structure corresponding to element precomputed data,
 * designed to be extended by extension implementors.
 */
typedef struct _xsltElemPreComp xsltElemPreComp;
typedef xsltElemPreComp *xsltElemPreCompPtr;

/**
 * xsltTransformFunction:
 * @ctxt: the XSLT transformation context
 * @node: the input node
 * @inst: the stylesheet node
 * @comp: the compiled information from the stylesheet
 *
 * Signature of the function associated to elements part of the
 * stylesheet language like xsl:if or xsl:apply-templates.
 */
typedef void (*xsltTransformFunction)(xsltTransformContextPtr ctxt,
                                      xmlNodePtr node, xmlNodePtr inst,
                                      xsltElemPreCompPtr comp);

/**
 * xsltSortFunc:
 * @ctxt:    a transformation context
 * @sorts:   the node-set to sort
 * @nbsorts: the number of sorts
 *
 * Signature of the function to use during sorting
 */
typedef void (*xsltSortFunc)(xsltTransformContextPtr ctxt, xmlNodePtr *sorts,
                             int nbsorts);

typedef enum {
    XSLT_FUNC_COPY = 1,
    XSLT_FUNC_SORT,
    XSLT_FUNC_TEXT,
    XSLT_FUNC_ELEMENT,
    XSLT_FUNC_ATTRIBUTE,
    XSLT_FUNC_COMMENT,
    XSLT_FUNC_PI,
    XSLT_FUNC_COPYOF,
    XSLT_FUNC_VALUEOF,
    XSLT_FUNC_NUMBER,
    XSLT_FUNC_APPLYIMPORTS,
    XSLT_FUNC_CALLTEMPLATE,
    XSLT_FUNC_APPLYTEMPLATES,
    XSLT_FUNC_CHOOSE,
    XSLT_FUNC_IF,
    XSLT_FUNC_FOREACH,
    XSLT_FUNC_DOCUMENT,
    XSLT_FUNC_WITHPARAM,
    XSLT_FUNC_PARAM,
    XSLT_FUNC_VARIABLE,
    XSLT_FUNC_WHEN,
    XSLT_FUNC_EXTENSION
} xsltStyleType;

/**
 * xsltElemPreCompDeallocator:
 * @comp:  the #xsltElemPreComp to free up
 *
 * Deallocates an #xsltElemPreComp structure.
 */
typedef void (*xsltElemPreCompDeallocator)(xsltElemPreCompPtr comp);

/**
 * xsltElemPreComp:
 *
 * The basic structure for compiled items of the AST of the XSLT processor.
 * This structure is also intended to be extended by extension implementors.
 * TODO: This is somehow not nice, since it has a "free" field, which
 *   derived stylesheet-structs do not have.
 */
struct _xsltElemPreComp {
    xsltElemPreCompPtr next;    /* next item in the global chained
					   list held by xsltStylesheet. */
    xsltStyleType type;         /* type of the element */
    xsltTransformFunction func; /* handling function */
    xmlNodePtr inst;            /* the node in the stylesheet's tree
					   corresponding to this item */

    /* end of common part */
    xsltElemPreCompDeallocator free; /* the deallocator */
};

/**
 * xsltStylePreComp:
 *
 * The abstract basic structure for items of the XSLT processor.
 * This includes:
 * 1) compiled forms of XSLT instructions (xsl:if, xsl:attribute, etc.)
 * 2) compiled forms of literal result elements
 * 3) compiled forms of extension elements
 */
typedef struct _xsltStylePreComp xsltStylePreComp;
typedef xsltStylePreComp *xsltStylePreCompPtr;

/*
* The old structures before refactoring.
*/

/**
 * _xsltStylePreComp:
 *
 * The in-memory structure corresponding to XSLT stylesheet constructs
 * precomputed data.
 */
struct _xsltStylePreComp {
    xsltElemPreCompPtr next;    /* chained list */
    xsltStyleType type;         /* type of the element */
    xsltTransformFunction func; /* handling function */
    xmlNodePtr inst;            /* the instruction */

    /*
     * Pre computed values.
     */

    const xmlChar *stype;      /* sort */
    int has_stype;             /* sort */
    int number;                /* sort */
    const xmlChar *order;      /* sort */
    int has_order;             /* sort */
    int descending;            /* sort */
    const xmlChar *lang;       /* sort */
    int has_lang;              /* sort */
    const xmlChar *case_order; /* sort */
    int lower_first;           /* sort */

    const xmlChar *use; /* copy, element */
    int has_use;        /* copy, element */

    int noescape; /* text */

    const xmlChar *name; /* element, attribute, pi */
    int has_name;        /* element, attribute, pi */
    const xmlChar *ns;   /* element */
    int has_ns;          /* element */

    const xmlChar *mode;    /* apply-templates */
    const xmlChar *modeURI; /* apply-templates */

    const xmlChar *test; /* if */

    xsltTemplatePtr templ; /* call-template */

    const xmlChar *select; /* sort, copy-of, value-of, apply-templates */

    int ver11;               /* document */
    const xmlChar *filename; /* document URL */
    int has_filename;        /* document */

    xsltNumberData numdata; /* number */

    xmlXPathCompExprPtr comp; /* a precompiled XPath expression */
    xmlNsPtr *nsList;         /* the namespaces in scope */
    int nsNr;                 /* the number of namespaces in scope */
};


/*
 * The in-memory structure corresponding to an XSLT Variable
 * or Param.
 */
typedef struct _xsltStackElem xsltStackElem;
typedef xsltStackElem *xsltStackElemPtr;
struct _xsltStackElem {
    struct _xsltStackElem *next; /* chained list */
    xsltStylePreCompPtr comp;    /* the compiled form */
    int computed;                /* was the evaluation done */
    const xmlChar *name;         /* the local part of the name QName */
    const xmlChar *nameURI;      /* the URI part of the name QName */
    const xmlChar *select;       /* the eval string */
    xmlNodePtr tree;             /* the sequence constructor if no eval
				    string or the location */
    xmlXPathObjectPtr value;     /* The value if computed */
    xmlDocPtr fragment; /* The Result Tree Fragments (needed for XSLT 1.0)
				   which are bound to the variable's lifetime. */
    int level;          /* the depth in the tree;
                                   -1 if persistent (e.g. a given xsl:with-param) */
    xsltTransformContextPtr
        context; /* The transformation context; needed to cache
                                        the variables */
    int flags;

    /* docs (owned by RVTs) referenced by the current value of this
       mvar; see libslax mvars-redo plan, Section 6 step 1 */
    int mvarDocsNr;         /* Nb of docs referenced */
    int mvarDocsMax;        /* Size of the docs array */
    xmlDocPtr *mvarDocsTab; /* the referenced docs */
};

/*
 * One entry in xsltTransformContext's frameTab: a real call-frame
 * stack, kept in lockstep with "depth" so every recursion step --
 * named template or pseudo-frame alike -- has a structured record of
 * who called it, from where, and which part of varsTab belongs to it.
 * This is what lets xsltFormatBacktrace() give a full backtrace with
 * no debugger attached.
 */
typedef struct _xsltCallFrame xsltCallFrame;
typedef xsltCallFrame *xsltCallFramePtr;
struct _xsltCallFrame {
    xmlNodePtr caller;     /* ctxt->inst at push time: the call site */
    xmlNodePtr inst;       /* this frame's own instruction/template elem */
    xsltTemplatePtr templ; /* NULL for a pseudo-frame */
    int varsBase;          /* ctxt->varsNr at push time */
};

/*
 * Note that we added a @compCtxt field to anchor an stylesheet compilation
 * context, since, due to historical reasons, various compile-time function
 * take only the stylesheet as argument and not a compilation context.
 */
struct _xsltStylesheet {
    /*
     * The stylesheet import relation is kept as a tree.
     */
    struct _xsltStylesheet *parent;
    struct _xsltStylesheet *next;
    struct _xsltStylesheet *imports;

    xsltDocumentPtr docList; /* the include document list */

    /*
     * General data on the style sheet document.
     */
    xmlDocPtr doc;                /* the parsed XML stylesheet */
    xmlDocPtr pristine;           /* copy of doc taken before compilation
                                     mutates it (whitespace stripping, ...);
                                     used by document("") to return the
                                     stylesheet's own source tree without
                                     reloading it from disk */
    xmlHashTablePtr stripSpaces;  /* the hash table of the strip-space and
				   preserve space elements */
    int stripAll;                 /* strip-space * (1) preserve-space * (-1) */
    xmlHashTablePtr cdataSection; /* the hash table of the cdata-section */

    /*
     * Global variable or parameters.
     */
    xsltStackElemPtr variables; /* linked list of param and variables */

    /*
     * Template descriptions.
     */
    xsltTemplatePtr templates;           /* the ordered list of templates */
    xmlHashTablePtr templatesHash;       /* hash table or wherever compiled
                                            templates information is stored */
    struct _xsltCompMatch *rootMatch;    /* template based on / */
    struct _xsltCompMatch *keyMatch;     /* template based on key() */
    struct _xsltCompMatch *elemMatch;    /* template based on * */
    struct _xsltCompMatch *attrMatch;    /* template based on @* */
    struct _xsltCompMatch *parentMatch;  /* template based on .. */
    struct _xsltCompMatch *textMatch;    /* template based on text() */
    struct _xsltCompMatch *piMatch;      /* template based on
                                            processing-instruction() */
    struct _xsltCompMatch *commentMatch; /* template based on comment() */

    /*
     * Namespace aliases.
     * NOTE: Not used in the refactored code.
     */
    xmlHashTablePtr nsAliases; /* the namespace alias hash tables */

    /*
     * Attribute sets.
     */
    xmlHashTablePtr attributeSets; /* the attribute sets hash tables */

    /*
     * Namespaces.
     * TODO: Eliminate this.
     */
    xmlHashTablePtr nsHash; /* the set of namespaces in use:
                                   ATTENTION: This is used for
                                   execution of XPath expressions; unfortunately
                                   it restricts the stylesheet to have distinct
                                   prefixes.
				   TODO: We need to get rid of this.
				 */
    void *nsDefs;           /* ATTENTION TODO: This is currently used to store
				   xsltExtDefPtr (in extensions.c) and
                                   *not* xmlNsPtr.
				 */

    /*
     * Key definitions.
     */
    void *keys; /* key definitions */

    /*
     * Output related stuff.
     */
    xmlChar *method;        /* the output method */
    xmlChar *methodURI;     /* associated namespace if any */
    xmlChar *version;       /* version string */
    xmlChar *encoding;      /* encoding string */
    int omitXmlDeclaration; /* omit-xml-declaration = "yes" | "no" */

    /*
     * Number formatting.
     */
    xsltDecimalFormatPtr decimalFormat;
    int standalone;         /* standalone = "yes" | "no" */
    xmlChar *doctypePublic; /* doctype-public string */
    xmlChar *doctypeSystem; /* doctype-system string */
    int indent;             /* should output being indented */
    xmlChar *mediaType;     /* media-type string */

    /*
     * Precomputed blocks.
     */
    xsltElemPreCompPtr preComps; /* list of precomputed blocks */
    int warnings;                /* number of warnings found at compilation */
    int errors;                  /* number of errors found at compilation */

    xmlChar *exclPrefix;     /* last excluded prefixes */
    xmlChar **exclPrefixTab; /* array of excluded prefixes */
    int exclPrefixNr;        /* number of excluded prefixes in scope */
    int exclPrefixMax;       /* size of the array */

    void *_private; /* user defined data */

    /*
     * Extensions.
     */
    xmlHashTablePtr extInfos; /* the extension data */
    int extrasNr;             /* the number of extras required */

    /*
     * For keeping track of nested includes
     */
    xsltDocumentPtr includes; /* points to last nested include */

    /*
     * dictionary: shared between stylesheet, context and documents.
     */
    xmlDictPtr dict;
    /*
     * precompiled attribute value templates.
     */
    void *attVTs;
    /*
     * if namespace-alias has an alias for the default stylesheet prefix
     * NOTE: Not used in the refactored code.
     */
    const xmlChar *defaultAlias;
    /*
     * bypass pre-processing (already done) (used in imports)
     */
    int nopreproc;
    /*
     * all document text strings were internalized
     */
    int internalized;
    /*
     * Literal Result Element as Stylesheet c.f. section 2.3
     */
    int literal_result;
    /*
    * The principal stylesheet
    */
    xsltStylesheetPtr principal;
    /*
     * Forwards-compatible processing
     */
    int forwards_compatible;

    xmlHashTablePtr namedTemplates; /* hash table of named templates */

    xmlXPathContextPtr xpathCtxt;

    unsigned long opLimit;
    unsigned long opCount;
};

typedef struct _xsltTransformCache xsltTransformCache;
typedef xsltTransformCache *xsltTransformCachePtr;
struct _xsltTransformCache {
    xmlDocPtr RVT;
    int nbRVT;
    xsltStackElemPtr stackItems;
    int nbStackItems;
#ifdef XSLT_DEBUG_PROFILE_CACHE
    int dbgCachedRVTs;
    int dbgReusedRVTs;
    int dbgCachedVars;
    int dbgReusedVars;
#endif
};

/*
 * The in-memory structure corresponding to an XSLT Transformation.
 */
typedef enum {
    XSLT_OUTPUT_XML = 0,
    XSLT_OUTPUT_HTML,
    XSLT_OUTPUT_TEXT
} xsltOutputType;

typedef void *(*xsltNewLocaleFunc)(const xmlChar *lang, int lowerFirst);
typedef void (*xsltFreeLocaleFunc)(void *locale);
typedef xmlChar *(*xsltGenSortKeyFunc)(void *locale, const xmlChar *lang);

typedef enum {
    XSLT_STATE_OK = 0,
    XSLT_STATE_ERROR,
    XSLT_STATE_STOPPED
} xsltTransformState;

struct _xsltTransformContext {
    xsltStylesheetPtr style; /* the stylesheet used */
    xsltOutputType type;     /* the type of output */

    xsltTemplatePtr templ;     /* the current template */
    int templNr;               /* Nb of templates in the stack */
    int templMax;              /* Size of the templtes stack */
    xsltTemplatePtr *templTab; /* the template stack */

    xsltStackElemPtr vars;     /* the current variable list */
    int varsNr;                /* Nb of variable list in the stack */
    int varsMax;               /* Size of the variable list stack */
    xsltStackElemPtr *varsTab; /* the variable list stack */
    int varsBase;              /* the var base for current templ */

    /*
     * Extensions
     */
    xmlHashTablePtr extFunctions; /* the extension functions */
    xmlHashTablePtr extElements;  /* the extension elements */
    xmlHashTablePtr extInfos;     /* the extension data */

    const xmlChar *mode;    /* the current mode */
    const xmlChar *modeURI; /* the current mode URI */

    xsltDocumentPtr docList; /* the document list */

    xsltDocumentPtr
        document;    /* the current source document; can be NULL if an RTF */
    xmlNodePtr node; /* the current node being processed */
    xmlNodeSetPtr nodeList; /* the current node list */
    /* xmlNodePtr current;			the node */

    xmlDocPtr output;  /* the resulting document */
    xmlNodePtr insert; /* the insertion node */

    xmlXPathContextPtr xpathCtxt; /* the XPath context */
    xsltTransformState state;     /* the current state */

    /*
     * Global variables
     */
    xmlHashTablePtr globalVars; /* the global variables and params */

    xmlNodePtr inst; /* the instruction in the stylesheet */

    int xinclude; /* should XInclude be processed */

    const char *outputFile; /* the output URI if known */

    int profile;   /* is this run profiled */
    long prof;     /* the current profiled value */
    int profNr;    /* Nb of templates in the stack */
    int profMax;   /* Size of the templtaes stack */
    long *profTab; /* the profile template stack */

    void *_private; /* user defined data */

    int extrasNr;               /* the number of extras used */
    int extrasMax;              /* the number of extras allocated */
    xsltRuntimeExtraPtr extras; /* extra per runtime information */

    xsltDocumentPtr styleList; /* the stylesheet docs list */
    void *sec;                 /* the security preferences if any */

    xmlGenericErrorFunc error; /* a specific error handler */
    void *errctx;              /* context for the error handler */

    xsltSortFunc sortfunc; /* a ctxt specific sort routine */

    /*
     * handling of temporary Result Value Tree
     * (XSLT 1.0 term: "Result Tree Fragment")
     */
    xmlDocPtr tmpRVT;     /* list of RVT without persistance */
    xmlDocPtr persistRVT; /* list of persistant RVTs */
    int ctxtflags;        /* context processing flags */

    /*
     * Speed optimization when coalescing text nodes
     */
    const xmlChar *lasttext;  /* last text node content */
    int lasttsize;            /* last text node size */
    int lasttuse;             /* last text node use */
    unsigned long *traceCode; /* pointer to the variable holding the mask */

    int parserOptions; /* parser options xmlParserOption */

    /*
     * dictionary: shared between stylesheet, context and documents.
     */
    xmlDictPtr dict;
    xmlDocPtr tmpDoc; /* Obsolete; not used in the library. */
    /*
     * all document text strings are internalized
     */
    int internalized;
    int nbKeys;
    int hasTemplKeyPatterns;
    xsltTemplatePtr currentTemplateRule; /* the Current Template Rule */
    xmlNodePtr initialContextNode;
    xmlDocPtr initialContextDoc;
    xsltTransformCachePtr cache;
    void *contextVariable;  /* the current variable item */
    xmlDocPtr localRVT;     /* list of local tree fragments; will be freed when
			   the instruction which created the fragment
                           exits */
    xmlDocPtr localRVTBase; /* Obsolete */
    int keyInitLevel;       /* Needed to catch recursive keys issues */
    int depth;              /* Needed to catch recursions */
    int maxTemplateDepth;
    int maxTemplateVars;

    /*
     * The real call-frame stack, kept in lockstep with "depth": one
     * entry per push/pop of "depth", so frameNr always equals depth.
     * See xsltCallFrame and xsltFormatBacktrace().
     */
    int frameNr;
    int frameMax;
    xsltCallFramePtr frameTab;

    /*
     * Set by xsltApplyXSLTTemplate() to the vars stack height it
     * sampled before running a template's xsl:param bindings, and
     * consumed by the very next framePush() for that same invocation.
     * This lets the pushed frame's varsBase land where the SLAX
     * debugger's own call-frame hook samples it -- before the
     * template's own parameters go on the stack -- so those
     * parameters are attributed to the template's own frame instead
     * of its caller's. -1 means "use ctxt->varsNr", the ordinary case
     * for every pseudo-frame push.
     */
    int frameVarsBasePending;
    unsigned long opLimit;
    unsigned long opCount;
    int sourceDocDirty;
    unsigned long currentId; /* For generate-id() */

    xsltNewLocaleFunc newLocale;
    xsltFreeLocaleFunc freeLocale;
    xsltGenSortKeyFunc genSortKey;

    /*
     * Avoid issuing multiple fatal errors; set by
     * xslRuntimeError()
     */
    int fatalErrorReported;

    /*
     * document() URIs that failed to load, each with the file state
     * at the time, so xsltLoadDocument() warns once per state instead
     * of on every call.  See struct _xsltFailedDoc in documents.c.
     */
    struct _xsltFailedDoc *failedDocs;
};

/*
 * Field accessors for the structs above (xsltStylesheet,
 * xsltTransformContext, xsltTemplate, xsltStackElem, xsltStylePreComp,
 * xsltDocument, xsltKeyDef, xsltKeyTable, xsltDecimalFormat), generated
 * by bin/gen-xsltaccessors.sh in two flavors: this lets consumers stop
 * touching struct internals directly so the in-memory layout can
 * change later without a tree-wide rewrite.
 *
 * ENABLE_ACCESSOR_INLINES (--enable-accessor-inlines, on by default)
 * picks the flavor: defined means "static inline" (today's behavior);
 * undefined means LIBXSLT_ACCESSORS_NOINLINE, which switches every TU
 * that includes this header over to the non-inline flavor, so an
 * -flto build can be checked for whether it re-inlines the
 * cross-library calls at link time with no measurable cost.
 */
#include <libbxslt/libbxsltconfig.h>

#ifndef ENABLE_ACCESSOR_INLINES
#define LIBXSLT_ACCESSORS_NOINLINE
#endif /* ENABLE_ACCESSOR_INLINES */

#ifdef LIBXSLT_ACCESSORS_NOINLINE
#include <libxslt/gen/xsltaccessors-decl.h>
#else
#include <libxslt/gen/xsltaccessors-inline.h>
#endif

/*
 * A handful of accessors aren't a plain generated field get/set: their
 * true storage lives somewhere other than the field a caller might
 * expect. Those are hand-written, not generated, and live in
 * xsltaccessors-custom.h instead of a gen/ file -- see that header's
 * top comment for why each one exists.
 */
#include "xsltaccessors-custom.h"

/**
 * CHECK_STOPPED:
 *
 * Macro to check if the XSLT processing should be stopped.
 * Will return from the function.
 */
#define CHECK_STOPPED                      \
    if (ctxt->state == XSLT_STATE_STOPPED) \
        return;

/**
 * CHECK_STOPPEDE:
 *
 * Macro to check if the XSLT processing should be stopped.
 * Will goto the error: label.
 */
#define CHECK_STOPPEDE                     \
    if (ctxt->state == XSLT_STATE_STOPPED) \
        goto error;

/**
 * CHECK_STOPPED0:
 *
 * Macro to check if the XSLT processing should be stopped.
 * Will return from the function with a 0 value.
 */
#define CHECK_STOPPED0                     \
    if (ctxt->state == XSLT_STATE_STOPPED) \
        return (0);

/*
 * The macro XML_CAST_FPTR is a hack to avoid a gcc warning about
 * possible incompatibilities between function pointers and object
 * pointers.  It is defined in libxml/hash.h within recent versions
 * of libxml2, but is put here for compatibility.
 */
#ifndef XML_CAST_FPTR
/**
 * XML_CAST_FPTR:
 * @fptr:  pointer to a function
 *
 * Macro to do a casting from an object pointer to a
 * function pointer without encountering a warning from
 * gcc
 *
 * #define XML_CAST_FPTR(fptr) (*(void **)(&fptr))
 * This macro violated ISO C aliasing rules (gcc4 on s390 broke)
 * so it is disabled now
 */

#define XML_CAST_FPTR(fptr) fptr
#endif
/*
 * Functions associated to the internal types
xsltDecimalFormatPtr	xsltDecimalFormatGetByName(xsltStylesheetPtr sheet,
						   xmlChar *name);
 */
XSLTPUBFUN xsltStylesheetPtr XSLTCALL xsltNewStylesheet (void);
XSLTPUBFUN xsltStylesheetPtr XSLTCALL
xsltParseStylesheetFile (const xmlChar *filename);
XSLTPUBFUN void XSLTCALL xsltFreeStylesheet (xsltStylesheetPtr style);
XSLTPUBFUN int XSLTCALL xsltIsBlank (xmlChar *str);
XSLTPUBFUN void XSLTCALL xsltFreeStackElemList (xsltStackElemPtr elem);
XSLTPUBFUN void XSLTCALL xsltStackElemReplaceValue (xsltStackElemPtr elem,
                                                    xmlXPathObjectPtr value);
XSLTPUBFUN void XSLTCALL
xsltStackElemReplaceMvarValue (xsltStackElemPtr elem, xmlXPathObjectPtr value);
XSLTPUBFUN xsltDecimalFormatPtr XSLTCALL
xsltDecimalFormatGetByName (xsltStylesheetPtr style, xmlChar *name);
XSLTPUBFUN xsltDecimalFormatPtr XSLTCALL xsltDecimalFormatGetByQName (
    xsltStylesheetPtr style, const xmlChar *nsUri, const xmlChar *name);

XSLTPUBFUN xsltStylesheetPtr XSLTCALL
xsltParseStylesheetProcess (xsltStylesheetPtr ret, xmlDocPtr doc);
XSLTPUBFUN void XSLTCALL xsltParseStylesheetOutput (xsltStylesheetPtr style,
                                                    xmlNodePtr cur);
XSLTPUBFUN xsltStylesheetPtr XSLTCALL xsltParseStylesheetDoc (xmlDocPtr doc);
XSLTPUBFUN xsltStylesheetPtr XSLTCALL
xsltParseStylesheetImportedDoc (xmlDocPtr doc, xsltStylesheetPtr style);
XSLTPUBFUN int XSLTCALL xsltParseStylesheetUser (xsltStylesheetPtr style,
                                                 xmlDocPtr doc);
XSLTPUBFUN xsltStylesheetPtr XSLTCALL xsltLoadStylesheetPI (xmlDocPtr doc);
XSLTPUBFUN void XSLTCALL xsltNumberFormat (xsltTransformContextPtr ctxt,
                                           xsltNumberDataPtr data,
                                           xmlNodePtr node);
XSLTPUBFUN xmlXPathError XSLTCALL
xsltFormatNumberConversion (xsltDecimalFormatPtr self, xmlChar *format,
                            double number, xmlChar **result);

XSLTPUBFUN void XSLTCALL xsltParseTemplateContent (xsltStylesheetPtr style,
                                                   xmlNodePtr templ);
XSLTPUBFUN int XSLTCALL xsltAllocateExtra (xsltStylesheetPtr style);
XSLTPUBFUN int XSLTCALL xsltAllocateExtraCtxt (xsltTransformContextPtr ctxt);
/*
 * Extra functions for Result Value Trees
 */
XSLTPUBFUN xmlDocPtr XSLTCALL xsltCreateRVT (xsltTransformContextPtr ctxt);
XSLTPUBFUN int XSLTCALL xsltRegisterTmpRVT (xsltTransformContextPtr ctxt,
                                            xmlDocPtr RVT);
XSLTPUBFUN int XSLTCALL xsltRegisterLocalRVT (xsltTransformContextPtr ctxt,
                                              xmlDocPtr RVT);
XSLTPUBFUN int XSLTCALL xsltRegisterPersistRVT (xsltTransformContextPtr ctxt,
                                                xmlDocPtr RVT);
XSLTPUBFUN int XSLTCALL xsltIsResultTreeFragment (xmlNodePtr node);
XSLTPUBFUN int XSLTCALL xsltExtensionInstructionResultRegister (
    xsltTransformContextPtr ctxt, xmlXPathObjectPtr obj);
XSLTPUBFUN int XSLTCALL
xsltExtensionInstructionResultFinalize (xsltTransformContextPtr ctxt);
XSLTPUBFUN int XSLTCALL xsltFlagRVTs (xsltTransformContextPtr ctxt,
                                      xmlXPathObjectPtr obj, int val);
XSLTPUBFUN void XSLTCALL xsltFreeRVTs (xsltTransformContextPtr ctxt);
XSLTPUBFUN void XSLTCALL xsltReleaseRVT (xsltTransformContextPtr ctxt,
                                         xmlDocPtr RVT);
/*
 * Extra functions for Attribute Value Templates
 */
XSLTPUBFUN void XSLTCALL xsltCompileAttr (xsltStylesheetPtr style,
                                          xmlAttrPtr attr);
XSLTPUBFUN xmlChar *XSLTCALL xsltEvalAVT (xsltTransformContextPtr ctxt,
                                          void *avt, xmlNodePtr node);
XSLTPUBFUN void XSLTCALL xsltFreeAVTList (void *avt);

/*
 * Extra function for successful xsltCleanupGlobals / xsltInit sequence.
 */

XSLTPUBFUN void XSLTCALL xsltUninit (void);

/************************************************************************
 *									*
 *  Compile-time functions for *internal* use only                      *
 *									*
 ************************************************************************/


/************************************************************************
 *									*
 *  Transformation-time functions for *internal* use only               *
 *									*
 ************************************************************************/
XSLTPUBFUN int XSLTCALL xsltInitCtxtKey (xsltTransformContextPtr ctxt,
                                         xsltDocumentPtr doc,
                                         xsltKeyDefPtr keyd);
XSLTPUBFUN int XSLTCALL xsltInitAllDocKeys (xsltTransformContextPtr ctxt);
#ifdef __cplusplus
}
#endif

#endif /* __XML_XSLT_H__ */
