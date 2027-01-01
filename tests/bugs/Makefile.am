#
# $Id$
#
# Copyright 2011, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.

TEST_CASES = \
    pr422249.slax \
    pr432942.slax \
    pr497958.slax

OTHER_TEST_CASES = \
    pr1486566.slax

# Scripts run from a copy whose name lacks the ".slax" suffix
NOSUFFIX_TEST_CASES = \
    doc-self.slax \
    doc-import.slax \
    doc-include.slax \
    url-escape.slax

# Scripts run under both --run and --stream, from a copy in out/ so the
# file name in an error report is stable
ERROR_TEST_CASES = \
    pin-err-global.slax \
    pin-err-set.slax \
    err-syntax-tab.slax \
    err-undef-tab.slax \
    neg-zero.slax

# Modules imported or included by NOSUFFIX_TEST_CASES, copied (suffix intact)
# next to them
NOSUFFIX_MODULES = \
    doc-import-a.slax \
    doc-import-b.slax \
    doc-include-a.slax \
    url-escape-a.slax

EXTRA_DIST = \
    ${TEST_CASES} \
    ${TEST_CASES:.slax=.xsl} \
    ${TEST_CASES:.slax=.slax2} \
    ${OTHER_TEST_CASES} \
    ${OTHER_TEST_CASES:.slax=.out} \
    ${NOSUFFIX_TEST_CASES} \
    ${NOSUFFIX_TEST_CASES:.slax=.xml} \
    ${NOSUFFIX_TEST_CASES:.slax=.out} \
    ${NOSUFFIX_MODULES} \
    ${ERROR_TEST_CASES} \
    ${ERROR_TEST_CASES:.slax=.xml} \
    ${ERROR_TEST_CASES:.slax=.out}

WIDTH = 80
WIDTH_ARG = --width ${WIDTH}
TEST_VERSION = 1.3
VERSION_ARG = --write-version ${TEST_VERSION}
VERSION_ARG12 = --write-version 1.2
F13 = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --format ${VERSION_ARG} ${WIDTH_ARG}
F12 = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --format ${VERSION_ARG12}

SLAXPROC=${top_builddir}/slaxproc/slaxproc
S2O = | ${SED} '1,/@@/d'
SPDEBUG=
S2X = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --slax-to-xslt
X2S = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --xslt-to-slax ${VERSION_ARG12}
SRUN = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --run
SRUN_STREAM = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --stream
SDUMP = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --format --dump-tree ${VERSION_ARG12}

all:

${SLAXPROC}:
	@(cd ${top_builddir}/slaxproc ; ${MAKE} slaxproc)

valgrind:
	@echo '## Running the regression tests under Valgrind'
	${MAKE} CHECKER='valgrind -q' tests

SCRIBBLE=DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MallocPreScribble=1

scribble:
	@echo '## Running the regression tests under MallocPreScribble'
	${MAKE} CHECKER="${SCRIBBLE}" tests

tests-run: ${SLAXPROC} main-tests other-tests nosuffix-tests error-tests

main-tests:
	@${MKDIR} -p out
	-@(for test in ${TEST_CASES} ; do \
	  echo "... $$test ..."; \
	  name=`${BASENAME} $$test .slax` ; \
	  ${S2X} ${srcdir}/$$test out/$$name.xsl ; \
	  ${CHECK_DIFF} ${srcdir}/$$name.xsl out/$$name.xsl ; \
	  ${X2S} out/$$name.xsl out/$$name.slax2 ; \
	  ${CHECK_DIFF} ${srcdir}/$$name.slax2 out/$$name.slax2 ; \
	done)

other-tests: ${SLAXPROC}
	@${MKDIR} -p out
	-@(for test in ${OTHER_TEST_CASES} ; do \
	  echo "... $$test ..."; \
	  name=`${BASENAME} $$test .slax` ; \
	  ${SDUMP} ${srcdir}/$$test > out/$$name.out 2>&1 ; \
	  ${CHECK_DIFF} ${srcdir}/$$name.out out/$$name.out ; \
	done)

nosuffix-tests: ${SLAXPROC}
	@${MKDIR} -p out
	@(for mod in ${NOSUFFIX_MODULES} ; do \
	  ${CP} ${srcdir}/$$mod out/$$mod ; \
	done)
	-@(for test in ${NOSUFFIX_TEST_CASES} ; do \
	  echo "... $$test ..."; \
	  name=`${BASENAME} $$test .slax` ; \
	  ${CP} ${srcdir}/$$test out/$$name ; \
	  (echo "== run" ; \
	   ${SRUN} out/$$name ${srcdir}/$$name.xml ; \
	   echo "" ; echo "== pin" ; \
	   ${SRUN_STREAM} out/$$name ${srcdir}/$$name.xml ; \
	   echo "") > out/$$name.out 2>&1 ; \
	  ${CHECK_DIFF} ${srcdir}/$$name.out out/$$name.out ; \
	done)

error-tests: ${SLAXPROC}
	@${MKDIR} -p out
	-@(for test in ${ERROR_TEST_CASES} ; do \
	  echo "... $$test ..."; \
	  name=`${BASENAME} $$test .slax` ; \
	  ${CP} ${srcdir}/$$test out/$$test ; \
	  (echo "== run" ; \
	   ${SRUN} out/$$test ${srcdir}/$$name.xml ; \
	   echo "" ; echo "== pin" ; \
	   ${SRUN_STREAM} out/$$test ${srcdir}/$$name.xml ; \
	   echo "") > out/$$name.out 2>&1 ; \
	  ${CHECK_DIFF} ${srcdir}/$$name.out out/$$name.out ; \
	done)

accept:
	-@(for test in ${TEST_CASES} ; do \
	  name=`${BASENAME} $$test .slax` ; \
	  ${CP} out/$$name.xsl ${srcdir}/$$name.xsl ; \
	  ${CP} out/$$name.slax2 ${srcdir}/$$name.slax2 ; \
	done)
	-@(for test in ${OTHER_TEST_CASES} ${NOSUFFIX_TEST_CASES} \
	      ${ERROR_TEST_CASES} ; do \
	  name=`${BASENAME} $$test .slax` ; \
	  ${CP} out/$$name.out ${srcdir}/$$name.out ; \
	done)

CLEANFILES =

include ${top_srcdir}/tests/report.mk

clean-local:
	${RM} -fr out
