#
# $Id$
#
# Copyright 2014-2016, Juniper Networks, Inc.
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
    -I${top_srcdir} \
    -I${top_builddir} \
    -I${top_builddir}/parrotdb \
    -I${top_builddir}/libnus \
    -I${top_builddir}/libpin \
    ${LIBXML_CFLAGS} \
    ${LIBXO_CFLAGS} \
    ${WARNINGS}

# Ick: maintained by hand!
TEST_CASES = \
pin_01.c \
pin_02.c \
pin_03.c \
pin_04.c \
pin_05.c \
pin_06.c \
pin_07.c \
pin_08.c \
pin_09.c

pin_01_test_SOURCES = pin_01.c
pin_02_test_SOURCES = pin_02.c
pin_03_test_SOURCES = pin_03.c
pin_04_test_SOURCES = pin_04.c
pin_05_test_SOURCES = pin_05.c
pin_06_test_SOURCES = pin_06.c
pin_07_test_SOURCES = pin_07.c
pin_08_test_SOURCES = pin_08.c
pin_09_test_SOURCES = pin_09.c

# pin_09 sets libslax's "rtfs" mode, which is in libslax's internals.
# These paths go first, ahead of any installed libxslt headers.
pin_09_test_CFLAGS = \
    -I${top_srcdir}/libslax \
    ${LIBXSLT_CFLAGS} \
    ${AM_CFLAGS}

# pin01 uses only the source tokenizer, so it links only libnus, as a
# check that libnus stands alone
pin_01_test_LDADD = \
    ${top_builddir}/libnus/libnus.la

# pin04 needs parrotdb
pin_04_test_LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/parrotdb/libparrotdb.la

# pin05 uses pin_filter_create which pulls in xo_filter symbols at runtime
pin_05_test_LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/libnus/libnus.la \
    ${top_builddir}/libpin/libpin.la \
    ${LIBXO_LIBS}

# pin06 also calls xmlReadFile directly, so it needs libxml2
pin_06_test_LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/libnus/libnus.la \
    ${top_builddir}/libpin/libpin.la \
    ${LIBXO_LIBS} \
    ${LIBXML_LIBS}

# pin07 likewise calls xmlReadFile directly
pin_07_test_LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/libnus/libnus.la \
    ${top_builddir}/libpin/libpin.la \
    ${LIBXO_LIBS} \
    ${LIBXML_LIBS}

# pin08 likewise calls xmlReadFile directly
pin_08_test_LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/libnus/libnus.la \
    ${top_builddir}/libpin/libpin.la \
    ${LIBXO_LIBS} \
    ${LIBXML_LIBS}

# pin09 calls slaxEnable(), the one real one-time application-startup
# hook, which registers libslax's pin_dyn_ops_t provider with libpin
# (slaxDynSetPinOps()); unlike pin01-pin08, it needs libslax itself and
# libslax's own libbxslt/libexslt dependencies
pin_09_test_LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/libnus/libnus.la \
    ${top_builddir}/libpin/libpin.la \
    ${top_builddir}/libslax/libslax.la \
    ${LIBXO_LIBS} \
    ${LIBXML_LIBS} \
    ${LIBXSLT_LIBS}

# TEST_CASES := $(shell cd ${srcdir} ; echo *.c )
SAVEDDATA := $(shell cd ${srcdir} ; echo saved/pin_*.out saved/pin_*.err)

TEST_FILES = ${TEST_CASES:.c=.test}
noinst_PROGRAMS = ${TEST_FILES}

LDADD = \
    ${top_builddir}/libpsu/libpsu.la \
    ${top_builddir}/libnus/libnus.la \
    ${top_builddir}/libpin/libpin.la

EXTRA_DIST = \
    ${TEST_CASES} \
    script.xml \
    script-ns.xml \
    pin_03.01.in \
    pin_03.02.in \
    pin_04.01.in \
    pin_04.02.in \
    pin_04.03.in \
    gen-data-xi04.py \
    pin_05.01.in \
    pin_05.02.in \
    pin_05.03.in \
    pin_06.01.in \
    pin_06.01.xml \
    pin_06.02.in \
    pin_06.02.xml \
    pin_07.01.in \
    pin_07.01.xml \
    pin_08.01.in \
    pin_08.01.xml \
    pin_08.02.in \
    pin_08.02.xml \
    pin_08.03.in \
    pin_08.03.xml \
    pin_08.04.in \
    pin_08.04.xml \
    pin_08.05.in \
    pin_08.05.xml \
    pin_08.06.in \
    pin_08.06.xml \
    pin_08.07.in \
    pin_08.07.xml \
    pin_08.08.in \
    pin_08.08.xml \
    pin_08.09.in \
    pin_08.09.xml \
    pin_08.10.in \
    pin_08.10.xml \
    pin_08.11.in \
    pin_08.11.xml \
    pin_08.12.in \
    pin_08.12.xml \
    pin_08.13.in \
    pin_08.13.xml \
    pin_08.14.in \
    pin_08.14.xml \
    pin_08.15.in \
    pin_08.15.xml \
    pin_08.16.in \
    pin_08.16.xml \
    pin_08.17.in \
    pin_08.17.xml \
    pin_08.18.in \
    pin_08.18.xml \
    pin_08.19.in \
    pin_08.19.xml \
    pin_08.20.in \
    pin_08.20.xml \
    pin_08.21.in \
    pin_08.21.xml \
    pin_08.22.in \
    pin_08.22.xml \
    pin_08.23.in \
    pin_08.23.xml \
    pin_08.24.in \
    pin_08.24.xml \
    pin_08.25.in \
    pin_08.25.xml \
    pin_08.26.in \
    pin_08.26.xml \
    pin_08.27.in \
    pin_08.27.xml \
    pin_08.28.in \
    pin_08.28.xml \
    pin_08.29.in \
    pin_08.29.xml \
    pin_08.30.in \
    pin_08.30.xml \
    pin_08.31.in \
    pin_08.31.xml \
    pin_08.32.in \
    pin_08.32.xml \
    pin_08.33.in \
    pin_08.33.xml \
    pin_08.34.in \
    pin_08.34.xml \
    pin_08.35.in \
    pin_08.35.xml \
    pin_08.36.in \
    pin_08.36.xml \
    pin_08.37.in \
    pin_08.37.xml \
    pin_08.38.in \
    pin_08.38.xml \
    pin_08.39.in \
    pin_08.39.xml \
    pin_08.40.in \
    pin_08.40.xml \
    pin_08.41.in \
    pin_08.41.xml \
    pin_08.42.in \
    pin_08.42.xml \
    pin_08.43.in \
    pin_08.43.xml \
    pin_08.44.in \
    pin_08.44.xml \
    pin_08.45.in \
    pin_08.45.xml \
    pin_08.46.in \
    pin_08.46.xml \
    pin_08.47.in \
    pin_08.47.xml \
    pin_08.47_inc.xsl \
    pin_08.48.in \
    pin_08.48.xml \
    pin_08.48_imp.xsl \
    pin_08.49.in \
    pin_08.49.xml \
    pin_08.50.in \
    pin_08.50.xml \
    pin_08.51.in \
    pin_08.51.xml \
    pin_08.52.in \
    pin_08.53.in \
    pin_08.53.xml \
    pin_08.54.in \
    pin_08.54.xml \
    pin_08.55.in \
    pin_08.55.xml \
    pin_08.56.in \
    pin_08.56.xml \
    pin_08.56b.xml \
    pin_08.57.in \
    pin_08.57.xml \
    pin_08.58.in \
    pin_08.58.xml \
    pin_08.59.in \
    pin_08.59.xml \
    pin_08.60.in \
    pin_08.60.xml \
    pin_08.61.in \
    pin_08.61.xml \
    pin_08.62.in \
    pin_08.62.xml \
    pin_08.63.in \
    pin_08.63.xml \
    pin_08.64.in \
    pin_08.64.xml \
    pin_08.65.in \
    pin_08.65.xml \
    pin_08.66.in \
    pin_08.66.xml \
    pin_08.67.in \
    pin_08.67.xml \
    pin_08.68.in \
    pin_08.68.xml \
    pin_08.71.in \
    pin_08.71.xml \
    pin_08.72.in \
    pin_08.73.in \
    pin_08.73.xml \
    pin_08.74.pending \
    pin_08.74.xml \
    pin_08.75.pending \
    pin_08.76.pending \
    pin_08.77.pending \
    pin_08.78.pending \
    pin_08.79.in \
    pin_08.79.xml \
    pin_08.80.in \
    pin_08.80.xml \
    pin_08.81.in \
    pin_08.81.xml \
    pin_08.82.in \
    pin_08.83.in \
    pin_08.83.xml \
    pin_08.84.in \
    pin_08.85.in \
    pin_08.85.xml \
    pin_08.86.in \
    pin_08.86.xml \
    pin_08.87.in \
    pin_08.87.xml \
    pin_08.88.in \
    pin_08.88.xml \
    pin_08.89.in \
    pin_08.89.xml \
    pin_08.90.in \
    pin_08.90.xml \
    pin_08.91.in \
    pin_08.91.xml \
    pin_08.92.in \
    pin_08.92.xml \
    pin_08.93.in \
    pin_08.93.xml \
    pin_08.94.in \
    pin_08.94.xml \
    pin_08.95.in \
    pin_08.95.xml \
    pin_08.96.in \
    pin_08.96.xml \
    pin_08.97.in \
    pin_08.97.xml \
    pin_08.98.in \
    pin_08.98.xml \
    pin_08.99.in \
    pin_08.99.xml \
    pin_08.100.in \
    pin_08.100.xml \
    pin_08.101.in \
    pin_08.101.xml \
    pin_08.102.in \
    pin_08.102.xml \
    pin_08.103.in \
    pin_08.103.xml \
    pin_08.104.in \
    pin_08.104.xml \
    pin_08.105.in \
    pin_08.105.xml \
    pin_08.106.in \
    pin_08.106.xml \
    pin_08.107.in \
    pin_08.107.xml \
    pin_08.108.in \
    pin_08.108.xml \
    pin_08.109.in \
    pin_08.109.xml \
    pin_08.110.in \
    pin_08.110.xml \
    pin_08.111.in \
    pin_08.111.xml \
    pin_08.112.in \
    pin_08.112.xml \
    pin_08.113.in \
    pin_08.113.xml \
    pin_08.114.in \
    pin_08.114.xml \
    pin_08.115.in \
    pin_08.115.xml \
    pin_08.116.in \
    pin_08.116.xml \
    pin_08.117.in \
    pin_08.117.xml \
    pin_08.118.in \
    pin_08.118.xml \
    pin_08.119.in \
    pin_08.119.xml \
    pin_08.120.in \
    pin_08.120.xml \
    pin_08.121.in \
    pin_08.121.xml \
    pin_08.122.in \
    pin_08.122.xml \
    pin_08.123.in \
    pin_08.123.xml \
    pin_08.124.in \
    pin_08.124.xml \
    pin_08.125.in \
    pin_08.125.xml \
    pin_08.126.in \
    pin_08.126.xml \
    pin_08.127.in \
    pin_08.127.xml \
    pin_08.128.in \
    pin_08.128.xml \
    pin_08.129.in \
    pin_08.129.xml \
    pin_08.130.in \
    pin_08.130.xml \
    pin_08.131.in \
    pin_08.131.xml \
    pin_08.132.in \
    pin_08.132.xml \
    pin_08.133.in \
    pin_08.133.xml \
    pin_08.134.in \
    pin_08.134.xml \
    pin_08.135.in \
    pin_08.135.xml \
    pin_08.136.in \
    pin_08.136.xml \
    pin_08.137.in \
    pin_08.137.xml \
    pin_08.138.in \
    pin_08.138.xml \
    pin_08.139.in \
    pin_08.139.xml \
    pin_08.140.in \
    pin_08.140.xml \
    pin_08.141.in \
    pin_08.141.xml \
    pin_08.142.in \
    pin_08.142.xml \
    pin_08.143.in \
    pin_08.143.xml \
    pin_08.144.in \
    pin_08.144.xml \
    pin_08.145.in \
    pin_08.145.xml \
    pin_08.146.in \
    pin_08.146.xml \
    pin_08.147.in \
    pin_08.147.xml \
    pin_08.148.in \
    pin_08.148.xml \
    pin_08.149.in \
    pin_08.149.xml \
    pin_08.150.in \
    pin_08.150.xml \
    pin_08.151.in \
    pin_08.151.xml \
    pin_08.152.in \
    pin_08.152.xml \
    pin_08.153.in \
    pin_08.153.xml \
    pin_08.154.in \
    pin_08.154.xml \
    pin_08.155.in \
    pin_08.155.xml \
    pin_08.156.in \
    pin_08.156.xml \
    pin_08.157.in \
    pin_08.157.xml \
    pin_08.158.in \
    pin_08.158.xml \
    pin_08.159.in \
    pin_08.159.xml \
    pin_08.160.in \
    pin_08.160.xml \
    pin_08.161.in \
    pin_08.161.xml \
    pin_08.162.in \
    pin_08.162.xml \
    pin_08.163.in \
    pin_08.163.xml \
    pin_08.164.in \
    pin_08.164.xml \
    pin_08.165.in \
    pin_08.165.xml \
    pin_08.166.in \
    pin_08.166.xml \
    pin_08.167.in \
    pin_08.167.xml \
    pin_08.168.in \
    pin_08.168.xml \
    pin_08.169.in \
    pin_08.169.xml \
    pin_08.170.in \
    pin_08.170.xml \
    pin_08.171.in \
    pin_08.171.xml \
    pin_08.172.in \
    pin_08.172.xml \
    pin_08.173.in \
    pin_08.173.xml \
    pin_08.174.in \
    pin_08.174.xml \
    pin_08.175.in \
    pin_08.175.xml \
    pin_08.176.in \
    pin_08.176.xml \
    pin_08.177.in \
    pin_08.177.xml \
    pin_08.178.in \
    pin_08.178.xml \
    pin_08.179.in \
    pin_08.179.xml \
    pin_08.180.in \
    pin_08.180.xml \
    pin_08.181.in \
    pin_08.181.xml \
    pin_08.182.in \
    pin_08.182.xml \
    pin_08.183.in \
    pin_08.183.xml \
    pin_08.184.in \
    pin_08.185.in \
    pin_08.186.in \
    pin_08.187.in \
    pin_08.187.xml \
    pin_08.188.in \
    pin_08.188.xml \
    pin_08.189.in \
    pin_08.189.xml \
    pin_08.190.in \
    pin_08.190.xml \
    pin_08.191.in \
    pin_08.191.xml \
    pin_08.192.in \
    pin_08.192.xml \
    pin_08.193.in \
    pin_08.193.xml \
    pin_08.194.in \
    pin_08.194.xml \
    pin_08.195.in \
    pin_08.195.xml \
    pin_08.196.in \
    pin_08.196.xml \
    pin_08.197.in \
    pin_08.197.xml \
    pin_08.198.in \
    pin_08.198.xml \
    pin_08.199.in \
    pin_08.199.xml \
    pin_08.200.in \
    pin_08.200.xml \
    pin_08.201.in \
    pin_08.202.in \
    pin_08.204.in \
    pin_08.205.in \
    pin_08.206.in \
    pin_08.207.in \
    pin_08.208.in \
    pin_08.208.xml \
    pin_08.209.in \
    pin_08.210.in \
    pin_08.210.xml \
    pin_08.211.in \
    pin_08.211.xml \
    pin_08.212.in \
    pin_08.212.xml \
    pin_08.213.in \
    pin_08.213.xml \
    pin_08.214.in \
    pin_08.214.xml \
    pin_08.215.in \
    pin_08.215.xml \
    pin_08.216.in \
    pin_08.216.xml \
    pin_08.217.in \
    pin_08.217.xml \
    pin_08.218.in \
    pin_08.218.xml \
    pin_08.219.in \
    pin_08.219.xml \
    pin_08.219_imp1.xsl \
    pin_08.219_imp2.xsl \
    pin_08.219_imp3.xsl \
    pin_08.220.in \
    pin_08.220.xml \
    pin_08.220_imp.xsl \
    pin_08.221.in \
    pin_08.221.xml \
    pin_08.221_imp.xsl \
    pin_08.222.in \
    pin_08.222.xml \
    pin_08.222_imp.xsl \
    pin_08.223.in \
    pin_08.223.xml \
    pin_08.223_imp.xsl \
    pin_09.01.in \
    pin_09.01.xml \
    pin_09.02.in \
    pin_09.02.xml \
    pin_09.03.in \
    pin_09.03.xml \
    pin_09.04.in \
    pin_09.04.xml \
    pin_09.05.in \
    pin_09.05.xml \
    pin_09.06.in \
    pin_09.06.xml \
    pin_09.07.in \
    pin_09.07.xml \
    pin_09.08.in \
    pin_09.08.xml \
    pin_09.09.in \
    pin_09.09.xml \
    pin_09.10.in \
    pin_09.10.xml \
    pin_09.11.in \
    pin_09.11.xml \
    pin_09.12.in \
    pin_09.12.xml \
    pin_09.13.in \
    pin_09.13.xml \
    pin_09.14.in \
    pin_09.14.xml \
    pin_09.15.in \
    pin_09.15.xml \
    pin_09.16.in \
    pin_09.16.xml \
    pin_09.17.in \
    pin_09.17.xml \
    pin_09.18.in \
    pin_09.18.xml \
    pin_09.19.in \
    ${SAVEDDATA}

S2O = | ${SED} '1,/@@/d'

all:

valgrind:
	@echo '## Running the regression tests under Valgrind'
	${MAKE} CHECKER='valgrind -q' tests

SCRIBBLE=DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MallocPreScribble=1

scribble:
	@echo '## Running the regression tests under MallocPreScribble'
	${MAKE} CHECKER="${SCRIBBLE}" tests

# Run the tests with each program also run under the MacOS leaks(1)
# tool; see leak_check in run-tests.sh.  Same as "make test TEST_LEAKS=1".
.PHONY: leaks
leaks:
	${MAKE} test TEST_LEAKS=1

#TEST_TRACE = set -x ; 

RUN_TESTS = ${srcdir}/../run-tests.sh $(if ${TEST_LEAKS},-L) -d ${srcdir}

tests-run: ${bin_PROGRAMS}
	@${MKDIR} -p out
	@${BASH} ${RUN_TESTS} $(if $(CHECKER),-C "$(CHECKER)") run ${TEST_FILES}

one:

accept:
	@${MKDIR} -p ${srcdir}/saved
	@${BASH} ${RUN_TESTS} accept ${TEST_FILES}

.c.test:
	$(AM_V_CC)$(LTCOMPILE) -MT $@ -MD -MP -MF $(DEPDIR)/$*.Tpo -o $@ $<

CLEANFILES = ${TEST_CASES:.c=.test}

include ${top_srcdir}/tests/report.mk
CLEANDIRS = out

clean-local:
	rm -rf ${CLEANDIRS}

SLAXPROC=${top_builddir}/slaxproc/slaxproc
BASEDIR=${top_srcdir}/tests/core

SKIP_FILES = \
test-authors-02.slax \
test-count-02.slax \
test-count-05.slax \
test-empty-11.slax \
test-empty-12.slax \
test-empty-13.slax \
test-empty-15.slax \
test-empty-16.slax \
test-empty-29.slax \
test-empty-31.slax

slax-convert:
	-echo "... converting slax files to xsl ..."
	-mkdir -p out/core
	-(cd ${BASEDIR}; ls *.slax) > out/core/all.files
	-comm -13 ${srcdir}/skip-slax-files.txt out/core/all.files > out/core/work.files
	-for i in `cat out/core/work.files` ; do \
		base=`basename $$i .slax` ; \
		${SLAXPROC} -x ${BASEDIR}/$$i > out/core/$$base.xsl ; \
		done

slax-test: slax-convert
	BASEDIR=${BASEDIR} ${BASH} ${RUN_TESTS} \
		run-slax out/core/*.xsl
