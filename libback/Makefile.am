#
# Copyright 2026, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.
#
# libback holds the table of backing technologies (back types), the
# inline dispatchers for their operations, and the node data types.
# back.h uses libbxml's generated accessors, so libbxml builds first.
# back_data.h needs nothing from libxml2, so libbxml and libnus use it.

if SLAX_WARNINGS_HIGH
SLAX_WARNINGS = HIGH
endif
if HAVE_GCC
GCC_WARNINGS = yes
endif
include ${top_srcdir}/warnings.mk

AM_CFLAGS = \
    -I${top_builddir} \
    -I${top_srcdir} \
    ${LIBXML_CFLAGS} \
    ${WARNINGS}

lib_LTLIBRARIES = libback.la

libbackincdir = ${includedir}/libback

libbackinc_HEADERS = \
    back.h \
    back_data.h

libback_la_SOURCES = \
    back.c \
    back_data.c

libback_la_LDFLAGS = -no-undefined
