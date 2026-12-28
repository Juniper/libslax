#
# Copyright 2011-2025, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.

SUBDIRS= \
    base \
    core \
    bugs \
    bxml \
    bxslt \
    reuse \
    errors \
    pa \
    pin \
    yangc

if WITH_SLAX_DEBUGGER
SUBDIRS += sdb
endif

CLEANFILES =

include ${top_srcdir}/tests/report.mk

tests-run:
	@(cur=`pwd` ; for dir in $(SUBDIRS) ; do \
		cd $$dir ; \
		REPORT_PATH="$${REPORT_PATH}$$dir/" $(MAKE) tests \
		    || ${REPORT_RECORD} $$dir "make tests failed" ; \
		cd $$cur ; \
	done)

accept:
	@(cur=`pwd` ; for dir in $(SUBDIRS) ; do \
		cd $$dir ; \
		$(MAKE) accept ; \
		cd $$cur ; \
	done)

valgrind:
	@echo '## Running the regression tests under Valgrind'
	@echo '## Go get a cup of coffee it is gonna take a while ...'
	${MAKE} CHECKER="valgrind -q" tests

SCRIBBLE=DYLD_INSERT_LIBRARIES=/usr/lib/libgmalloc.dylib MallocPreScribble=1

scribble:
	@echo '## Running the regression tests under scribble'
	@echo '## Go get a cup of coffee it is gonna take a while ...'
	${MAKE} CHECKER="${SCRIBBLE}" tests

EXTRA_DIST = run-tests.sh report.mk
