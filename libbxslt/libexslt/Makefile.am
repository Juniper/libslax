if SLAX_WARNINGS_HIGH
SLAX_WARNINGS = HIGH
endif
if HAVE_GCC
GCC_WARNINGS = yes
endif
include ${top_srcdir}/warnings.mk

AM_CFLAGS = ${WARNINGS}

AM_CPPFLAGS = \
    -I$(top_builddir) \
    -I$(top_srcdir) \
    -I$(top_srcdir)/libbxslt \
    -I$(top_srcdir)/libbxslt/libxslt \
    -I$(top_srcdir)/libbxslt/libexslt \
    -I$(top_builddir)/libbxslt \
    -I$(top_builddir)/libbxslt/libxslt \
    -I$(top_builddir)/libbxslt/libexslt \
    -I$(top_builddir)/libbxml/include \
    -I$(top_srcdir)/libbxml/include

lib_LTLIBRARIES = libbexslt.la

exsltincdir = $(includedir)/libexslt

exsltinc_HEADERS =                      \
	exslt.h				\
	exsltexports.h
nodist_exsltinc_HEADERS =               \
	exsltconfig.h

libbexslt_la_SOURCES =                  \
	exslt.c				\
	common.c			\
	crypto.c			\
	math.c				\
	sets.c				\
	functions.c			\
	strings.c			\
	date.c				\
	saxon.c				\
	libexslt.h			\
	dynamic.c

libbexslt_la_CFLAGS = $(AM_CFLAGS) $(LIBGCRYPT_CFLAGS)

libbexslt_la_LIBADD = \
    $(top_builddir)/libpsu/libpsu.la \
    $(top_builddir)/libbxslt/libxslt/libbxslt.la \
    $(top_builddir)/libbxml/libbxml.la \
    $(EXTRA_LIBS) $(LIBGCRYPT_LIBS) $(LIBM)

libbexslt_la_LDFLAGS = $(AM_LDFLAGS) -no-undefined \
		      -version-info $(LIBEXSLT_VERSION_INFO)

man_MANS = libexslt.3

EXTRA_DIST = $(man_MANS)
