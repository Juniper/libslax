/**
 * @file
 * 
 * @brief set of routines to process strings
 * 
 * type and interfaces needed for the internal string handling
 *              of the library, especially UTF8 processing.
 *
 * @copyright See Copyright for the status of this software.
 *
 * @author Daniel Veillard
 */

#ifndef __XML_STRING_H__
#define __XML_STRING_H__

#include <stdarg.h>
#include <libxml/xmlversion.h>
#include <libpsu/psucommon.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * This is a basic byte in an UTF-8 encoded string.
 * It's unsigned allowing to pinpoint case where char * are assigned
 * to xmlChar * (possibly making serialization back impossible).
 */
typedef unsigned char xmlChar;

/*
 * Cast a mutable char * to an xmlChar *.  Use this when the
 * destination genuinely needs a writable pointer.
 */
static inline xmlChar *
xmlCharFromChar (char *str)
{
    return (xmlChar *) str;
}

/*
 * Cast a const char * to a const xmlChar *.  This is the common
 * case: the destination only ever reads the string.
 */
static inline const xmlChar *
xmlCharConstFromChar (const char *str)
{
    return (const xmlChar *) str;
}

/*
 * Drop const from a char * that must reach a mutable xmlChar *
 * destination, for sources that can't themselves be made non-const
 * (a string literal, or a public API's const parameter).  Uses
 * const_drop() rather than a cast, so it doesn't trip -Wcast-qual.
 */
static inline xmlChar *
xmlCharFromConstChar (const char *str)
{
    /*
     * Warning: this is the reusable EVIL-cast wrapper itself (see the
     * const_drop() comment in psucommon.h); callers use it instead of
     * calling const_drop() directly for exactly the same legacy-
     * non-const-API bridge case.
     */
    return (xmlChar *) const_drop(str);
}

static inline const char *
charFromXmlCharConst (const xmlChar *str)
{
    return (const char *) str;
}

static inline char *
charFromXmlChar (xmlChar *str)
{
    return (char *) str;
}

/*
 * xmlChar handling
 */
XMLPUBFUN xmlChar *xmlStrdup (const xmlChar *cur);
XMLPUBFUN char *xmlStrdup2 (const char *str);
XMLPUBFUN int xmlAtoi (const xmlChar *nptr);
XMLPUBFUN xmlChar *xmlStrndup (const xmlChar *cur, int len);
XMLPUBFUN xmlChar *xmlCharStrndup (const char *cur, int len);
XMLPUBFUN xmlChar *xmlCharStrdup (const char *cur);
XMLPUBFUN xmlChar *xmlStrsub (const xmlChar *str, int start, int len);
XMLPUBFUN const xmlChar *xmlStrchr (const xmlChar *str, xmlChar val);
XMLPUBFUN xmlChar *xmlStrchru (xmlChar *str, xmlChar val);
XMLPUBFUN const xmlChar *xmlStrstr (const xmlChar *str, const xmlChar *val);
XMLPUBFUN const xmlChar *xmlStrcasestr (const xmlChar *str, const xmlChar *val);
XMLPUBFUN int xmlStrcmp (const xmlChar *str1, const xmlChar *str2);
XMLPUBFUN int xmlStrncmp (const xmlChar *str1, const xmlChar *str2, int len);
XMLPUBFUN int xmlStrcasecmp (const xmlChar *str1, const xmlChar *str2);
XMLPUBFUN int xmlStrncasecmp (const xmlChar *str1, const xmlChar *str2,
                              int len);
XMLPUBFUN int xmlStrEqual (const xmlChar *str1, const xmlChar *str2);
XMLPUBFUN int xmlStrQEqual (const xmlChar *pref, const xmlChar *name,
                            const xmlChar *str);
XMLPUBFUN int xmlStrlen (const xmlChar *str);
XMLPUBFUN xmlChar *xmlStrcat (xmlChar *cur, const xmlChar *add);
XMLPUBFUN xmlChar *xmlStrncat (xmlChar *cur, const xmlChar *add, int len);
XMLPUBFUN xmlChar *xmlStrncatNew (const xmlChar *str1, const xmlChar *str2,
                                  int len);
XMLPUBFUN int xmlStrPrintf (xmlChar *buf, int len, const char *msg, ...)
    LIBXML_ATTR_FORMAT(3, 4);
XMLPUBFUN int xmlStrVPrintf (xmlChar *buf, int len, const char *msg, va_list ap)
    LIBXML_ATTR_FORMAT(3, 0);

XMLPUBFUN int xmlGetUTF8Char (const unsigned char *utf, int *len);
XMLPUBFUN int xmlCheckUTF8 (const unsigned char *utf);
XMLPUBFUN int xmlUTF8Strsize (const xmlChar *utf, int len);
XMLPUBFUN xmlChar *xmlUTF8Strndup (const xmlChar *utf, int len);
XMLPUBFUN const xmlChar *xmlUTF8Strpos (const xmlChar *utf, int pos);
XMLPUBFUN int xmlUTF8Strloc (const xmlChar *utf, const xmlChar *utfchar);
XMLPUBFUN xmlChar *xmlUTF8Strsub (const xmlChar *utf, int start, int len);
XMLPUBFUN int xmlUTF8Strlen (const xmlChar *utf);
XMLPUBFUN int xmlUTF8Size (const xmlChar *utf);
XMLPUBFUN int xmlUTF8Charcmp (const xmlChar *utf1, const xmlChar *utf2);

#ifdef __cplusplus
}
#endif
#endif /* __XML_STRING_H__ */
