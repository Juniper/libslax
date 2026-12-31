#
# Copyright 2026, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.

# Test inputs in this directory:
#   NAME.yang, NAME.opts       compiled by yangc into out/NAME.ydb
#   NAME-TAG.xml, NAME-TAG.opts  validated against NAME's schema
#   NAME-TAG.edit              edit-config request applied by "yangc edit"
#   NAME.dump                  also read back with --dump-db
#   NAME.corrupt               damaged copies (truncate magic version)
#                              that --dump-db must refuse
# Output is compared with saved/NAME.{out,err} and saved/NAME-TAG.{out,err}.
# See do_run_yangc in ../run-tests.sh.

TEST_YANG := $(shell cd ${srcdir} ; echo *.yang )
TEST_XML := $(shell cd ${srcdir} ; echo *-*.xml )
TEST_EDIT := $(shell cd ${srcdir} ; echo *-*.edit )
TEST_OPTS := $(shell cd ${srcdir} ; echo *.opts *.dump *.corrupt )
SAVEDDATA := $(shell cd ${srcdir} ; echo saved/*.out saved/*.err )

YANGC = ${top_builddir}/yangc/yangc
YANGC_OPTS = -p ${top_builddir}/libyangc/modules -p ${srcdir}/modules
RUN_TESTS = YANGC_OPTS="${YANGC_OPTS}" ${BASH} ${srcdir}/../run-tests.sh \
    $(if ${TEST_LEAKS},-L) $(if ${CHECKER},-C "${CHECKER}") \
    -d ${srcdir} -y ${YANGC}

# The RFC 6991 revisions of the common types, for revision-selection
# tests.  Built here, in the build directory.
EXTRACT = ${top_srcdir}/bin/rfc-extract-yang.sh
RFC6991 = ${top_srcdir}/libyangc/RFC/rfc6991.txt
MODULES_6991 = modules-6991
MODULES_6991_STAMP = ${MODULES_6991}/.stamp

${MODULES_6991_STAMP}: ${EXTRACT} ${RFC6991}
	rm -rf ${MODULES_6991}
	$(MKDIR_P) ${MODULES_6991}
	sh ${EXTRACT} ${RFC6991} ${MODULES_6991}
	touch ${MODULES_6991_STAMP}

all-local: ${MODULES_6991_STAMP}

${YANGC}:
	@(cd ${top_builddir}/yangc ; ${MAKE} yangc)

# Run the tests with each program also run under the MacOS leaks(1)
# tool; see leak_check in run-tests.sh.  Same as "make test TEST_LEAKS=1".
.PHONY: leaks
leaks:
	${MAKE} test TEST_LEAKS=1

tests-run: ${YANGC} ${MODULES_6991_STAMP}
	@${MKDIR_P} out
	@${RUN_TESTS} run-yangc

one:

accept:
	@${MKDIR_P} ${srcdir}/saved
	@${RUN_TESTS} accept-yangc

EXTRA_DIST = \
    ${TEST_YANG} \
    ${TEST_XML} \
    ${TEST_EDIT} \
    ${TEST_OPTS} \
    ${SAVEDDATA}

CLEANFILES = ${MODULES_6991_STAMP}

include ${top_srcdir}/tests/report.mk
CLEANDIRS = out ${MODULES_6991}

clean-local:
	rm -rf ${CLEANDIRS}
