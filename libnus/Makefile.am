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
    nus_code.h \
    nus_common.h \
    nus_nav.h \
    nus_node.h \
    nus_nodeset.h \
    nus_output.h \
    nus_output_method.h \
    nus_output_store.h \
    nus_output_stream.h \
    nus_source.h \
    nus_srcfile.h \
    nus_tree.h \
    nus_workspace.h

libnus_la_SOURCES = \
    nus_nav.c \
    nus_output.c \
    nus_output_method.c \
    nus_output_store.c \
    nus_output_json.c \
    nus_output_stream.c \
    nus_output_text.c \
    nus_output_xml.c \
    nus_source.c \
    nus_tree.c \
    nus_workspace.c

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
    gen/nus_rule_id_gen.h \
    gen/nus_rstate_id_gen.h \
    gen/nus_node_id_gen.h \
    gen/nus_ns_map_id_gen.h \
    gen/nus_srcfile_id_gen.h \
    gen/nus_body_instr_id_gen.h \
    gen/nus_apply_id_gen.h \
    gen/nus_op_id_gen.h \
    gen/nus_name_id_gen.h \
    gen/nus_node_gen.h \
    gen/nus_ns_map_gen.h \
    gen/nus_srcfile_gen.h \
    gen/nus_nodeset_chunk_gen.h \
    gen/nus_nodeset_info_gen.h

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
