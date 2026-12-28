## Process this file with automake to produce Makefile.in

SUBDIRS =
if WITH_GLOB
SUBDIRS += fuzz
endif
DIST_SUBDIRS = fuzz

AM_CPPFLAGS = \
	-I$(top_builddir) -I$(top_srcdir) \
	-I$(top_builddir)/libbxml -I$(top_srcdir)/libbxml \
	-I$(top_builddir)/libbxml/include -I$(top_srcdir)/libbxml/include

noinst_PROGRAMS = \
	runsuite \
	runtest \
	runxmlconf \
	testModule \
	testapi \
	testcatalog \
	testchar \
	testdict \
	testlimits \
	testparser \
	testrecurse

DEPS = $(top_builddir)/libbxml/libbxml.la
LDADDS = $(top_builddir)/libbxml/libbxml.la

runtest_SOURCES=runtest.c httploader.c
runtest_DEPENDENCIES = $(DEPS)
runtest_LDADD= $(THREAD_LIBS) $(Z_LIBS) $(LDADDS)

testrecurse_SOURCES=testrecurse.c
testrecurse_DEPENDENCIES = $(DEPS)
testrecurse_LDADD= $(LDADDS)

testlimits_SOURCES=testlimits.c
testlimits_DEPENDENCIES = $(DEPS)
testlimits_LDADD= $(LDADDS)

testcatalog_SOURCES=testcatalog.c
testcatalog_DEPENDENCIES = $(DEPS)
testcatalog_LDADD= $(LDADDS)

testchar_SOURCES=testchar.c
testchar_DEPENDENCIES = $(DEPS)
testchar_LDADD= $(LDADDS)

testdict_SOURCES=testdict.c
testdict_DEPENDENCIES = $(DEPS)
testdict_LDADD= $(LDADDS)

testparser_SOURCES=testparser.c
testparser_DEPENDENCIES = $(DEPS)
testparser_LDADD= $(LDADDS)

runsuite_SOURCES=runsuite.c
runsuite_DEPENDENCIES = $(DEPS)
runsuite_LDADD= $(LDADDS)

testModule_SOURCES=testModule.c
testModule_DEPENDENCIES = $(DEPS)
testModule_LDADD= $(LDADDS)

noinst_LTLIBRARIES = testdso.la
testdso_la_SOURCES = testdso.c
testdso_la_LDFLAGS = $(AM_LDFLAGS) \
		     -module -no-undefined -avoid-version -rpath $(libdir)

rebuild_testapi:
	cd $(top_srcdir)/libbxml && python3 codegen/genTestApi.py $(abs_builddir)

testapi_SOURCES=testapi.c
testapi_DEPENDENCIES = $(DEPS)
testapi_LDADD= $(LDADDS)

runxmlconf_SOURCES=runxmlconf.c
runxmlconf_DEPENDENCIES = $(DEPS)
runxmlconf_LDADD= $(LDADDS)

check-local:
	[ -d test   ] || $(LN_S) $(srcdir)/test  test
	[ -d result ] || $(LN_S) $(srcdir)/result result
	$(CHECKER) ./runtest$(EXEEXT)
	$(CHECKER) ./testrecurse$(EXEEXT)
	$(CHECKER) ./testapi$(EXEEXT)
	$(CHECKER) ./testcatalog$(EXEEXT)
	$(CHECKER) ./testchar$(EXEEXT)
	$(CHECKER) ./testdict$(EXEEXT)
	$(CHECKER) ./testparser$(EXEEXT)
	$(CHECKER) ./testModule$(EXEEXT)
	$(CHECKER) ./runxmlconf$(EXEEXT) -d $(srcdir)/test/xmlconf
	$(CHECKER) ./runsuite$(EXEEXT)
if WITH_OUTPUT_SOURCES
if WITH_DEBUG_SOURCES
	test/scripts/test.sh $(top_builddir)/libbxml/xmllint$(EXEEXT)
endif
if WITH_CATALOG_SOURCES
	ASAN_OPTIONS=detect_leaks=0 test/catalogs/test.sh $(top_builddir)/libbxml/xmlcatalog$(EXEEXT)
	ASAN_OPTIONS=detect_leaks=0 test/catalogs/test_sgml.sh $(top_builddir)/libbxml/xmlcatalog$(EXEEXT)
endif
endif

# Compatibility names so the top-level `tests`/`accept` loop (tests/Makefile.am)
# can drive this directory the same way it drives the other tests/* dirs.

runtests: check

S2O = | ${SED} '1,/@@/d'

tests-run:
	@${MKDIR} -p out
	-@(for base in check; do \
	    echo "... bxml ... $$base ..." ; \
	    $(MAKE) $$base > out/check.out 2> out/check.err ; \
	    ${CHECK_DIFFS} ${srcdir}/saved/$$base out/$$base ; \
	done);

accept:
	-@(for base in check; do \
	    ${CP} out/$$base.out ${srcdir}/saved/$$base.out ; \
	    ${CP} out/$$base.err ${srcdir}/saved/$$base.err ; \
	done);

# runtest has its own built-in "update results in place" mode (-u),
# which overwrites the baselines under $(srcdir)/result with freshly
# generated output from its own compareFileMem() checks -- separate
# from, and not touched by, the "accept" target above, which only
# refreshes the aggregate out/check.{out,err} snapshot used by
# CHECK_DIFFS.
accept-results:
	cd $(srcdir) && $(abs_builddir)/runtest -u

diff-results:
	cd $(srcdir) && $(abs_builddir)/runtest -d

VALGRIND = valgrind -q --leak-check=full --error-exitcode=1

check-valgrind valgrind:
	@echo '## Running the regression tests under Valgrind'
	@echo '## Go get a cup of coffee it is gonna take a while ...'
	$(MAKE) check CHECKER="$(LIBTOOL) --mode=execute $(VALGRIND)"

CLEANFILES = missing.lst runsuite.log runxmlconf.log test.out \
	     *.gcda *.gcno *.res test result

include ${top_srcdir}/tests/report.mk

dist-hook:
	(cd $(srcdir) ; tar -cf - --exclude .git test result) | (cd $(distdir); tar xf -)

.PHONY: tests test
