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

# ${LIBXO_CFLAGS} follows the in-tree libbxml flags, so an installed
# libxml2 under libxo's prefix doesn't shadow the in-tree headers.
AM_CFLAGS = \
    -DLIBSLAX_XMLSOFT_NEED_PRIVATE \
    -I${top_builddir} \
    -I${top_builddir}/yangc \
    -I${top_builddir}/parrotdb \
    -I${top_builddir}/libnus \
    -I${top_builddir}/libpin \
    -I${top_srcdir} \
    -DYANGC_MODDIR=\"${datadir}/yangc/modules\" \
    ${LIBXML_CFLAGS} \
    ${LIBXO_CFLAGS} \
    ${WARNINGS}

lib_LTLIBRARIES = libyangc.la

libyangcincdir = ${includedir}/libyangc

libyangcinc_HEADERS = \
    yangc.h \
    yc_data.h \
    yc_valid.h

noinst_HEADERS = \
    yc_build.h \
    yc_defs.h \
    yc_finish.h \
    yc_int.h \
    yc_store.h \
    yc_type.h \
    yc_vint.h

libyangc_la_SOURCES = \
    yc_augment.c \
    yc_build.c \
    yc_data_nus.c \
    yc_data_xml.c \
    yc_db.c \
    yc_store.c \
    yc_deviate.c \
    yc_defs.c \
    yc_diag.c \
    yc_edit.c \
    yc_error.c \
    yc_finish.c \
    yc_grammar.c \
    yc_kw.c \
    yc_leafref.c \
    yc_lex.c \
    yc_load.c \
    yc_netconf.c \
    yc_parse.c \
    yc_type.c \
    yc_valid.c \
    yc_version.c \
    yc_view.c \
    yc_vtype.c \
    yc_xpath.c \
    yc_xrun.c \
    yc_yin.c

libyangc_la_LIBADD = \
    $(top_builddir)/libpin/libpin.la \
    $(top_builddir)/libbxml/libbxml.la \
    $(top_builddir)/libnus/libnus.la \
    $(top_builddir)/libback/libback.la \
    $(top_builddir)/libpsu/libpsu.la \
    $(top_builddir)/parrotdb/libparrotdb.la \
    ${LIBXO_LIBS}

bin_PROGRAMS = yangc

yangc_SOURCES = yangc_main.c

# yangc also links libslax, for the stylesheet-side extensions used
# by later phases.
yangc_LDADD = \
    libyangc.la \
    ${top_builddir}/libslax/libslax.la \
    ${LIBXSLT_LIBS} \
    ${LIBXML_LIBS} \
    ${LIBXO_LIBS}

#
# Generated headers (atom types)
#
GEN_CODE = ${top_srcdir}/bin/gen-code.sh
GEN_STAMP = gen/.stamp

GENERATED = \
    gen/yc_stmt_id_gen.h \
    gen/yc_module_id_gen.h \
    gen/yc_snode_id_gen.h \
    gen/yc_type_id_gen.h \
    gen/yc_range_id_gen.h \
    gen/yc_pattern_id_gen.h \
    gen/yc_enum_id_gen.h \
    gen/yc_ident_id_gen.h \
    gen/yc_feature_id_gen.h \
    gen/yc_expr_id_gen.h \
    gen/yc_ext_id_gen.h \
    gen/yc_extinst_id_gen.h \
    gen/yc_lref_id_gen.h \
    gen/yc_list_id_gen.h \
    gen/yc_stmt_funcs_gen.h \
    gen/yc_module_funcs_gen.h \
    gen/yc_snode_funcs_gen.h \
    gen/yc_type_funcs_gen.h \
    gen/yc_range_funcs_gen.h \
    gen/yc_pattern_funcs_gen.h \
    gen/yc_enum_funcs_gen.h \
    gen/yc_ident_funcs_gen.h \
    gen/yc_feature_funcs_gen.h \
    gen/yc_expr_funcs_gen.h \
    gen/yc_ext_funcs_gen.h \
    gen/yc_extinst_funcs_gen.h \
    gen/yc_lref_funcs_gen.h

BUILT_SOURCES = ${GENERATED}

$(GEN_STAMP): $(GEN_CODE)
	$(MKDIR_P) gen
	sh $(GEN_CODE) yc
	touch $(GEN_STAMP)

$(GENERATED): $(GEN_STAMP)
	@test -f $@ || $(MAKE) $(AM_MAKEFLAGS) $(GEN_STAMP)

gen_headers: $(GEN_STAMP)

#
# The standard IETF modules, extracted from the RFCs in RFC/ at build
# time.  Everything lands in the build directory.
#
EXTRACT = ${top_srcdir}/bin/rfc-extract-yang.sh
RFC_DIR = ${srcdir}/RFC
MODULE_RFCS = 9911 6241 6243 7952 8342 8525 8040 8791 8294
MODULE_DIR = modules
MODULE_STAMP = ${MODULE_DIR}/.stamp

${MODULE_STAMP}: ${EXTRACT} $(foreach n,${MODULE_RFCS},${RFC_DIR}/rfc$(n).txt)
	rm -rf ${MODULE_DIR}
	$(MKDIR_P) ${MODULE_DIR}
	for n in ${MODULE_RFCS} ; do \
	    sh ${EXTRACT} ${RFC_DIR}/rfc$$n.txt ${MODULE_DIR} || exit 1 ; \
	done
	touch ${MODULE_STAMP}

all-local: ${MODULE_STAMP}

install-data-local: ${MODULE_STAMP}
	$(MKDIR_P) $(DESTDIR)${datadir}/yangc/modules
	for f in ${MODULE_DIR}/*.yang ; do \
	    $(INSTALL_DATA) $$f $(DESTDIR)${datadir}/yangc/modules ; \
	done

uninstall-local:
	rm -rf $(DESTDIR)${datadir}/yangc/modules

EXTRA_DIST = \
    RFC/rfc3986.txt \
    RFC/rfc4648.txt \
    RFC/rfc5234.txt \
    RFC/rfc5277.txt \
    RFC/rfc6020.txt \
    RFC/rfc6110.txt \
    RFC/rfc6241.txt \
    RFC/rfc6243.txt \
    RFC/rfc6991.txt \
    RFC/rfc7405.txt \
    RFC/rfc7895.txt \
    RFC/rfc7950.txt \
    RFC/rfc7951.txt \
    RFC/rfc7952.txt \
    RFC/rfc8040.txt \
    RFC/rfc8294.txt \
    RFC/rfc8342.txt \
    RFC/rfc8525.txt \
    RFC/rfc8791.txt \
    RFC/rfc9911.txt

CLEANFILES = $(GEN_STAMP) ${MODULE_STAMP}

CLEANDIRS = gen ${MODULE_DIR}

clean-local:
	rm -rf ${CLEANDIRS}
