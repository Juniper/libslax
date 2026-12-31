#
# Copyright 2026, Juniper Networks, Inc.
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

AM_CFLAGS = \
    -DLIBSLAX_XMLSOFT_NEED_PRIVATE \
    -I${top_builddir} \
    -I${top_srcdir}/libyangc \
    -I${top_builddir}/libyangc \
    -I${top_builddir}/parrotdb \
    -I${top_builddir}/libnus \
    -I${top_builddir}/libpin \
    -I${top_srcdir} \
    ${LIBXML_CFLAGS} \
    ${LIBXO_CFLAGS} \
    ${WARNINGS}

bin_PROGRAMS = yangc

yangc_SOURCES = yangc.c

# yangc also links libslax, for the stylesheet-side extensions used
# by later phases.
yangc_LDADD = \
    ${top_builddir}/libyangc/libyangc.la \
    ${top_builddir}/libslax/libslax.la \
    ${LIBXSLT_LIBS} \
    ${LIBXML_LIBS} \
    ${LIBXO_LIBS}
