#
# $Id$
#
# Copyright 2011-2025, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.

TEST_XML := $(shell cd ${srcdir} ; echo *.xml )
TEST_CASES := $(shell cd ${srcdir} ; echo *.slax )

EXTRA_DIST = \
    ${TEST_XML} \
    ${TEST_CASES} \
    ${addprefix saved/, ${TEST_CASES:.slax=.xsl}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.slax2}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.err}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.out}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.xsl3}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.slax3}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.err3}} \
    ${addprefix saved/, ${TEST_CASES:.slax=.out3}}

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
SRUN = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --run --indent --exslt

# The "--rtfs" variants, exercising the classic shadow/temp-variable
# hoisting and "exsl:node-set()" wrap (see build/plans/rtf-wrap-opt-in.rst).
# Golden files for these use the same basename with a "3" suffix added
# (saved/$base.xsl3, saved/$base.slax3, saved/$base.out3, saved/$base.err3).
S2X_RTFS = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --rtfs --slax-to-xslt
X2S_RTFS = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --rtfs --xslt-to-slax ${VERSION_ARG12}
SRUN_RTFS = ${CHECKER} ${SLAXPROC} ${SPDEBUG} --rtfs --run --indent --exslt

# Remove the line numbers that libxslt emits, which breaks our tests
CLEANLINES = sed -i.bak 's/\(Unimplemented block at\).*\(preproc.c\):.*/\1 \2/'

CLEANFILES =

include ${top_srcdir}/tests/report.mk
CLEANDIRS = out

# For MacOS debugging.  Docs are:
# https://developer.apple.com/library/archive/documentation/Performance/Conceptual/ManagingMemory/Articles/MallocDebug.html
#
# Also available in lldb via the "env" command:
#    lldb slaxproc/.libs/slaxproc -- -F -n foo.slax
#    env DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib
#    env MallocPreScribble=1
#    run
#
SCRIBBLE=DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MallocPreScribble=1

all:

${SLAXPROC}:
	@(cd ${top_builddir}/slaxproc ; ${MAKE} slaxproc)

valgrind:
	@echo '## Running the regression tests under Valgrind'
	${MAKE} CHECKER='valgrind -q' tests

scribble:
	@echo '## Running the regression tests under MallocPreScribble'
	${MAKE} CHECKER="${SCRIBBLE}" tests

#TEST_TRACE = set -x ; 

TEST_ONE = \
 base=`${BASENAME} $$test .slax` ; \
 ${S2X} ${srcdir}/$$test out/$$base.xsl ; \
 ${CHECK_DIFF} ${srcdir}/saved/$$base.xsl out/$$base.xsl ; \
 ${X2S} out/$$base.xsl out/$$base.slax2 ; \
 ${CHECK_DIFF} ${srcdir}/saved/$$base.slax2 out/$$base.slax2 ; \
 ${SRUN} ${srcdir}/$$test ${srcdir}/$$data \
   > out/$$base.out 2> out/$$base.err ; \
 ${CLEANLINES} out/$$base.err ; \
 ${CHECK_DIFFS} ${srcdir}/saved/$$base out/$$base

TEST_ONE_RTFS = \
 base=`${BASENAME} $$test .slax` ; \
 ${S2X_RTFS} ${srcdir}/$$test out/$$base.xsl3 ; \
 ${CHECK_DIFF} ${srcdir}/saved/$$base.xsl3 out/$$base.xsl3 ; \
 ${X2S_RTFS} out/$$base.xsl3 out/$$base.slax3 ; \
 ${CHECK_DIFF} ${srcdir}/saved/$$base.slax3 out/$$base.slax3 ; \
 ${SRUN_RTFS} ${srcdir}/$$test ${srcdir}/$$data \
   > out/$$base.out3 2> out/$$base.err3 ; \
 ${CLEANLINES} out/$$base.err3 ; \
 ${CHECK_DIFF} ${srcdir}/saved/$$base.out3 out/$$base.out3 ; \
 ${CHECK_DIFF} ${srcdir}/saved/$$base.err3 out/$$base.err3

TEST_TWO = \
 ${F13} out/$$base.slax2 out/$$base.slax3 ; \
 ${F12} out/$$base.slax3 out/$$base.slax4 ; \
 ${F13} out/$$base.slax4 out/$$base.slax5 ; \
 ${DIFF} out/$$base.slax3 out/$$base.slax5 \
   || { echo "FAIL: round-trip mismatch $$base" ; \
        ${REPORT_RECORD} out/$$base.slax5 \
            "round-trip mismatch (slax3 vs slax5)" ; }

tests-run: ${SLAXPROC}
	@${MKDIR} -p out
	-@(for data in ${TEST_XML} ; do \
	    basedata=`${BASENAME} $$data .xml` ; \
	    cases=`cd ${srcdir} ; echo $${basedata}-*.slax`; \
	    (for test in $$cases ; do \
	      echo "... $$test ..."; \
	      ${TEST_ONE}; \
	      ${TEST_ONE_RTFS}; \
              true; \
	    done); \
	done)

two: ${SLAXPROC}
	@${MKDIR} -p out
	-@(for data in ${TEST_XML} ; do \
	    basedata=`${BASENAME} $$data .xml` ; \
	    cases=`cd ${srcdir} ; echo $${basedata}-*.slax`; \
	    (for test in $$cases ; do \
	      echo "... $$test ..."; \
	      ${TEST_ONE}; \
	      ${TEST_TWO}; \
              true; \
	    done); \
	done)

one:
	-@(test=${TEST_CASE}; data=${TEST_DATA}; ${TEST_ONE} ; ${TEST_ONE_RTFS} ; true)

accept:
	-@(for data in ${TEST_XML} ; do \
	    basedata=`${BASENAME} $$data .xml` ; \
	    cases=`cd ${srcdir} ; echo $${basedata}-*.slax`; \
	    (for test in $$cases ; do \
	      echo "... $$test ..."; \
	      base=`${BASENAME} $$test .slax` ; \
	      ${CP} out/$$base.xsl ${srcdir}/saved/$$base.xsl ; \
	      ${CP} out/$$base.slax2 ${srcdir}/saved/$$base.slax2 ; \
	      ${CP} out/$$base.out ${srcdir}/saved/$$base.out ; \
	      ${CP} out/$$base.err ${srcdir}/saved/$$base.err ; \
	      ${CP} out/$$base.xsl3 ${srcdir}/saved/$$base.xsl3 ; \
	      ${CP} out/$$base.slax3 ${srcdir}/saved/$$base.slax3 ; \
	      ${CP} out/$$base.out3 ${srcdir}/saved/$$base.out3 ; \
	      ${CP} out/$$base.err3 ${srcdir}/saved/$$base.err3 ; \
	    done); \
	done)
