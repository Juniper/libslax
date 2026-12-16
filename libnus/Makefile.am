#
# Copyright 2026, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.
#
# libnus is the data side of libpin: the workspace and node store,
# trees, node-sets, navigation, the source tokenizer, the output API
# and its store, and the compiled-code layout.  It must not use
# libpin; bin/check-layering.sh checks that.

if SLAX_WARNINGS_HIGH
SLAX_WARNINGS = HIGH
endif
if HAVE_GCC
GCC_WARNINGS = yes
endif
include ${top_srcdir}/warnings.mk

AM_CFLAGS = \
    -I${top_builddir} \
    -I${top_builddir}/parrotdb \
    -I${top_builddir}/libnus \
    -I${top_srcdir} \
    ${LIBXO_CFLAGS} \
    ${WARNINGS}

lib_LTLIBRARIES = libnus.la

libnusincdir = ${includedir}/libnus

libnusinc_HEADERS = \
    pin_code.h \
    pin_common.h \
    pin_nav.h \
    pin_node.h \
    pin_nodeset.h \
    pin_output.h \
    pin_output_store.h \
    pin_source.h \
    pin_tree.h \
    pin_workspace.h

libnus_la_SOURCES = \
    pin_nav.c \
    pin_output.c \
    pin_output_store.c \
    pin_output_xml.c \
    pin_source.c \
    pin_tree.c \
    pin_workspace.c

libnus_la_LDFLAGS = -no-undefined

libnus_la_LIBADD = \
    $(top_builddir)/libpsu/libpsu.la \
    $(top_builddir)/parrotdb/libparrotdb.la \
    ${LIBXO_LIBS}

GEN_CODE = ${top_srcdir}/bin/gen-code.sh
GEN_STAMP = gen/.stamp

# The installed headers include these as "gen/...", so they are
# installed beside them.
libnusgendir = ${libnusincdir}/gen

GENERATED = \
    gen/pin_rule_id_gen.h \
    gen/pin_rstate_id_gen.h \
    gen/pin_node_id_gen.h \
    gen/pin_ns_map_id_gen.h \
    gen/pin_body_instr_id_gen.h \
    gen/pin_apply_id_gen.h \
    gen/pin_op_id_gen.h \
    gen/pin_name_id_gen.h \
    gen/pin_node_gen.h \
    gen/pin_ns_map_gen.h \
    gen/pin_nodeset_chunk_gen.h \
    gen/pin_nodeset_info_gen.h

nodist_libnusgen_HEADERS = ${GENERATED}

BUILT_SOURCES = ${GENERATED}

$(GEN_STAMP): $(GEN_CODE)
	$(MKDIR_P) gen
	sh $(GEN_CODE) nus
	touch $(GEN_STAMP)

$(GENERATED): $(GEN_STAMP)
	@test -f $@ || $(MAKE) $(AM_MAKEFLAGS) $(GEN_STAMP)

gen_headers: $(GEN_STAMP)

CLEANFILES = $(GEN_STAMP)

CLEANDIRS = gen

clean-local:
	rm -rf ${CLEANDIRS}
