#
# Copyright 2011-2013, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.

SUBDIRS = bit exslt os db xutil
if WITH_LIBCURL
SUBDIRS += curl
endif

DIST_SUBDIRS = bit curl exslt os db xutil

svnignore:
	svn propset svn:ignore -F ${srcdir}/.svnignore ${srcdir}
