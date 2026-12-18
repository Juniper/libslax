#
# Copyright 2011-2025, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.

if SLAX_WARNINGS_HIGH
SLAX_WARNINGS = HIGH
endif
if HAVE_GCC
GCC_WARNINGS = yes
endif
include ${top_srcdir}/warnings.mk
include ${top_srcdir}/lto.mk

BISON_COMMAND = ${BISON} -kvd -b slaxparser
ECHO_BISON_0 = @echo "  BISON " $@;
ECHO_BISON_ = ${ECHO_BISON_${AM_DEFAULT_VERBOSITY}}
ECHO_BUILD_0 = @echo "  BUILD " $@;
ECHO_BUILD_ = ${ECHO_BUILD_${AM_DEFAULT_VERBOSITY}}

slaxincdir = ${includedir}/libslax

AM_CFLAGS = \
    -I${top_builddir} \
    -I${top_builddir}/libnus \
    -I${top_builddir}/libpin \
    -I${top_srcdir} \
    -I${top_srcdir}/libbxml/include \
    -I${top_srcdir}/libbxslt \
    ${LIBXSLT_CFLAGS} \
    ${LIBXML_CFLAGS} \
    ${LIBXO_CFLAGS} \
    ${WARNINGS}

AM_CFLAGS += \
    -DLIBSLAX_XMLSOFT_NEED_PRIVATE \
    -DSLAX_EXTDIR=\"${SLAX_EXTDIR}\" \
    $(LTO_CFLAGS)

lib_LTLIBRARIES = libslax.la
libslax_la_LDFLAGS = $(LTO_LDFLAGS)
libslax_la_LIBADD = $(top_builddir)/libpsu/libpsu.la
libslax_la_LIBADD += $(top_builddir)/parrotdb/libparrotdb.la
libslax_la_LIBADD += $(top_builddir)/libnus/libnus.la
libslax_la_LIBADD += $(top_builddir)/libback/libback.la
libslax_la_LIBADD += $(top_builddir)/libpin/libpin.la
libslax_la_LIBADD += ${LIBXO_LIBS}
libslax_la_LIBADD += ${LIBXSLT_LIBS} ${LIBXML_LIBS}

slaxinc_HEADERS = \
     slax.h \
     slaxdata.h \
     slaxdyn.h \
     xmlsoft.h

noinst_HEADERS = \
    jsonlexer.h \
    jsonwriter.h \
    slaxext.h \
    slaxhumanize.h \
    slaxinternals.h \
    slaxio.h \
    slaxlexer.h \
    slaxloader.h \
    slaxnames.h \
    slaxprofiler.h \
    slaxstring.h \
    slaxtree.h \
    yamlwriter.h

SLAXHEADERS = ${noinst_HEADERS} slaxparser.h

libslax_la_SOURCES = \
    jsonlexer.c \
    jsonwriter.c \
    slaxdebugger.c \
    slaxdyn.c \
    slaxext.c \
    slaxio.c \
    slaxlexer.c \
    slaxloader.c \
    slaxmvar.c \
    slaxparser.c \
    slaxprofiler.c \
    slaxstring.c \
    slaxtree.c \
    slaxwriter.c \
    yamlwriter.c

slaxparser.h: slaxparser.c
${libslax_la_SOURCES:.c=.o}: ${SLAXHEADERS}
${libslax_la_SOURCES:.c=.lo}: ${SLAXHEADERS}

if WITH_ISOCLINE
AM_CFLAGS += ${ISOCLINE_CFLAGS}
libslax_la_SOURCES += slaxisocline.c

ISOCLINE_AMALGAM_SRCS = \
    ${ISOCLINE_DIR}/src/attr.c \
    ${ISOCLINE_DIR}/src/bbcode.c \
    ${ISOCLINE_DIR}/src/editline.c \
    ${ISOCLINE_DIR}/src/editline_help.c \
    ${ISOCLINE_DIR}/src/editline_history.c \
    ${ISOCLINE_DIR}/src/editline_completion.c \
    ${ISOCLINE_DIR}/src/highlight.c \
    ${ISOCLINE_DIR}/src/undo.c \
    ${ISOCLINE_DIR}/src/history.c \
    ${ISOCLINE_DIR}/src/keybind.c \
    ${ISOCLINE_DIR}/src/completers.c \
    ${ISOCLINE_DIR}/src/completions.c \
    ${ISOCLINE_DIR}/src/term.c \
    ${ISOCLINE_DIR}/src/tty_esc.c \
    ${ISOCLINE_DIR}/src/tty.c \
    ${ISOCLINE_DIR}/src/stringbuf.c \
    ${ISOCLINE_DIR}/src/common.c

slaxisocline.$(OBJEXT): ${ISOCLINE_AMALGAM_SRCS}
slaxisocline.lo: ${ISOCLINE_AMALGAM_SRCS}
endif

SED_ARGS = \
-e 's:int yyparse (void);::' \
-e 's/yyparse (void[^;]*/slaxParse (slax_data_t *slax_data)/' \
-e 's/int yynerrs = 0/int yynerrs UNUSED = 0/' \
-e 's:yyvs = yyvsa;:yyvs = yyvsa; bzero(yyvsa, sizeof(yyvsa));:'

slaxparser.c: slaxparser-out.y
	${ECHO_BISON_${V}}${BISON_COMMAND} -o slaxparser.c slaxparser-out.y
	@${MV} slaxparser.c slaxparser.c.old
	@${SED} ${SED_ARGS} < slaxparser.c.old  > slaxparser.c
	@${RM} slaxparser.c.old

CLEANFILES = slaxparser.h slaxparser.c slaxparser.output

#
# See the comment at the top of slaxparser-xp.y for details
#
SLAXPIECES = \
    ${srcdir}/slaxparser.y \
    ${srcdir}/slaxparser-xp.y \
    slaxparser-xpl.y \
    ${srcdir}/slaxparser-tail.y


if HAVE_BISON30
BISON_HEADER = "%param {slax_data_t *slax_data}"
else
BISON_HEADER = 
endif

slaxparser-out.y: ${SLAXPIECES}
	${ECHO_BUILD_${V}}(echo ${BISON_HEADER} ; cat ${SLAXPIECES} ) > $@

if HAVE_READLINE
LIBS += -L/opt/local/lib -lreadline
endif

if HAVE_LIBEDIT
LIBS += -ledit
endif

EXTRA_DIST = \
    slaxparser.y \
    slaxparser-xp.y \
    slaxparser-tail.y

man_MANS = libslax.3x
EXTRA_DIST += libslax.3x

CLEANFILES += slaxparser-out.y slaxparser-xpl.y

slaxparser-xpl.y: slaxparser-xp.y
	${ECHO_BUILD_${V}}sed 's/xp_/xpl_/g' < ${srcdir}/slaxparser-xp.y > slaxparser-xpl.y

clean-slaxparser:
	${RM} -f slaxparser-xpl.y slaxparser-out.y

INTERNAL_DIR = ${DESTDIR}${slaxincdir}/internal
INTERNAL_FILES = ${noinst_HEADERS} ${SLAXPIECES}

install-exec-hook:
	@echo Installing internal header files ... ; \
		mkdir -p ${INTERNAL_DIR} ; \
		chmod +w ${INTERNAL_DIR} ; \
		for file in ${INTERNAL_FILES}; do \
                    if [ -f $$file ]; then \
                       fpath=$$file ; \
                    else \
                       fpath=${srcdir}/$$file ; \
                    fi ; \
		    ${CP} $$fpath ${INTERNAL_DIR} ; \
                done
	@echo Installing slaxconfig.h ... ; \
		${CP} slaxconfig.h ${DESTDIR}${slaxincdir}/

uninstall-hook:
	@echo UnInstalling internal header files ... ; \
		for file in ${INTERNAL_FILES}; do \
		    ${RM} -f ${INTERNAL_DIR}/`basename $$file`  ; \
                done
	@echo UnInstalling slaxconfig.h ... ; \
		${RM} ${DESTDIR}${slaxincdir}/slaxconfig.h
