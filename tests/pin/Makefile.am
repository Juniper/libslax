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
    -DPIN_TEST_BUILDDIR=\"${abs_top_builddir}\" \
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
    pin_test.h \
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
    pin_08.001.in \
    pin_08.001.xml \
    pin_08.002.in \
    pin_08.002.xml \
    pin_08.003.in \
    pin_08.003.xml \
    pin_08.004.in \
    pin_08.004.xml \
    pin_08.005.in \
    pin_08.005.xml \
    pin_08.006.in \
    pin_08.006.xml \
    pin_08.007.in \
    pin_08.007.xml \
    pin_08.008.in \
    pin_08.008.xml \
    pin_08.009.in \
    pin_08.009.xml \
    pin_08.010.in \
    pin_08.010.xml \
    pin_08.011.in \
    pin_08.011.xml \
    pin_08.012.in \
    pin_08.012.xml \
    pin_08.013.in \
    pin_08.013.xml \
    pin_08.014.in \
    pin_08.014.xml \
    pin_08.015.in \
    pin_08.015.xml \
    pin_08.016.in \
    pin_08.016.xml \
    pin_08.017.in \
    pin_08.017.xml \
    pin_08.018.in \
    pin_08.018.xml \
    pin_08.019.in \
    pin_08.019.xml \
    pin_08.020.in \
    pin_08.020.xml \
    pin_08.021.in \
    pin_08.021.xml \
    pin_08.022.in \
    pin_08.022.xml \
    pin_08.023.in \
    pin_08.023.xml \
    pin_08.024.in \
    pin_08.024.xml \
    pin_08.025.in \
    pin_08.025.xml \
    pin_08.026.in \
    pin_08.026.xml \
    pin_08.027.in \
    pin_08.027.xml \
    pin_08.028.in \
    pin_08.028.xml \
    pin_08.029.in \
    pin_08.029.xml \
    pin_08.030.in \
    pin_08.030.xml \
    pin_08.031.in \
    pin_08.031.xml \
    pin_08.032.in \
    pin_08.032.xml \
    pin_08.033.in \
    pin_08.033.xml \
    pin_08.034.in \
    pin_08.034.xml \
    pin_08.035.in \
    pin_08.035.xml \
    pin_08.036.in \
    pin_08.036.xml \
    pin_08.037.in \
    pin_08.037.xml \
    pin_08.038.in \
    pin_08.038.xml \
    pin_08.039.in \
    pin_08.039.xml \
    pin_08.040.in \
    pin_08.040.xml \
    pin_08.041.in \
    pin_08.041.xml \
    pin_08.042.in \
    pin_08.042.xml \
    pin_08.043.in \
    pin_08.043.xml \
    pin_08.044.in \
    pin_08.044.xml \
    pin_08.045.in \
    pin_08.045.xml \
    pin_08.046.in \
    pin_08.046.xml \
    pin_08.047.in \
    pin_08.047.xml \
    pin_08.47_inc.xsl \
    pin_08.048.in \
    pin_08.048.xml \
    pin_08.48_imp.xsl \
    pin_08.049.in \
    pin_08.049.xml \
    pin_08.050.in \
    pin_08.050.xml \
    pin_08.051.in \
    pin_08.051.xml \
    pin_08.052.in \
    pin_08.053.in \
    pin_08.053.xml \
    pin_08.054.in \
    pin_08.054.xml \
    pin_08.055.in \
    pin_08.055.xml \
    pin_08.056.in \
    pin_08.056.xml \
    pin_08.56b.xml \
    pin_08.057.in \
    pin_08.057.xml \
    pin_08.058.in \
    pin_08.058.xml \
    pin_08.059.in \
    pin_08.059.xml \
    pin_08.060.in \
    pin_08.060.xml \
    pin_08.061.in \
    pin_08.061.xml \
    pin_08.062.in \
    pin_08.062.xml \
    pin_08.063.in \
    pin_08.063.xml \
    pin_08.064.in \
    pin_08.064.xml \
    pin_08.065.in \
    pin_08.065.xml \
    pin_08.066.in \
    pin_08.066.xml \
    pin_08.067.in \
    pin_08.067.xml \
    pin_08.068.in \
    pin_08.068.xml \
    pin_08.071.in \
    pin_08.071.xml \
    pin_08.072.in \
    pin_08.073.in \
    pin_08.073.xml \
    pin_08.74.pending \
    pin_08.74.xml \
    pin_08.75.pending \
    pin_08.76.pending \
    pin_08.77.pending \
    pin_08.78.pending \
    pin_08.079.in \
    pin_08.079.xml \
    pin_08.080.in \
    pin_08.080.xml \
    pin_08.081.in \
    pin_08.081.xml \
    pin_08.082.in \
    pin_08.083.in \
    pin_08.083.xml \
    pin_08.084.in \
    pin_08.085.in \
    pin_08.085.xml \
    pin_08.086.in \
    pin_08.086.xml \
    pin_08.087.in \
    pin_08.087.xml \
    pin_08.088.in \
    pin_08.088.xml \
    pin_08.089.in \
    pin_08.089.xml \
    pin_08.090.in \
    pin_08.090.xml \
    pin_08.091.in \
    pin_08.091.xml \
    pin_08.092.in \
    pin_08.092.xml \
    pin_08.093.in \
    pin_08.093.xml \
    pin_08.094.in \
    pin_08.094.xml \
    pin_08.095.in \
    pin_08.095.xml \
    pin_08.096.in \
    pin_08.096.xml \
    pin_08.097.in \
    pin_08.097.xml \
    pin_08.098.in \
    pin_08.098.xml \
    pin_08.099.in \
    pin_08.099.xml \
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
    pin_08.203.in \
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
    pin_08.224.in \
    pin_08.224.xml \
    pin_08.225.in \
    pin_08.225.xml \
    pin_08.226.in \
    pin_08.226.xml \
    pin_08.227.in \
    pin_08.227.xml \
    pin_08.228.in \
    pin_08.228.xml \
    pin_08.229.in \
    pin_08.229.xml \
    pin_08.230.in \
    pin_08.230.xml \
    pin_08.231.in \
    pin_08.231.xml \
    pin_08.232.in \
    pin_08.232.xml \
    pin_08.233.in \
    pin_08.233.xml \
    pin_08.234.in \
    pin_08.234.xml \
    pin_08.235.in \
    pin_08.235.xml \
    pin_08.236.in \
    pin_08.236.xml \
    pin_08.237.in \
    pin_08.237.xml \
    pin_08.238.in \
    pin_08.238.xml \
    pin_08.239.in \
    pin_08.239.xml \
    pin_08.240.in \
    pin_08.240.xml \
    pin_08.241.in \
    pin_08.241.xml \
    pin_08.242.in \
    pin_08.242.xml \
    pin_08.243.in \
    pin_08.243.xml \
    pin_08.244.in \
    pin_08.244.xml \
    pin_08.245.in \
    pin_08.245.xml \
    pin_08.246.in \
    pin_08.246.xml \
    pin_08.247.in \
    pin_08.247.xml \
    pin_08.248.in \
    pin_08.248.xml \
    pin_08.249.in \
    pin_08.249.xml \
    pin_08.250.in \
    pin_08.251.in \
    pin_08.251.xml \
    pin_08.252.in \
    pin_08.252.xml \
    pin_08.253.in \
    pin_08.253.xml \
    pin_08.254.in \
    pin_08.254.xml \
    pin_08.255.in \
    pin_08.256.in \
    pin_08.256.xml \
    pin_08.257.in \
    pin_08.257.xml \
    pin_08.258.in \
    pin_08.258.xml \
    pin_08.259.in \
    pin_08.259.xml \
    pin_08.260.in \
    pin_08.260.xml \
    pin_08.261.in \
    pin_08.261.xml \
    pin_08.262.in \
    pin_08.262.xml \
    pin_08.262_ia.xsl \
    pin_08.262_ib.xsl \
    pin_08.263.in \
    pin_08.263.xml \
    pin_08.264.in \
    pin_08.264.xml \
    pin_08.265.in \
    pin_08.265.xml \
    pin_08.266.in \
    pin_08.266.xml \
    pin_08.267.in \
    pin_08.267.xml \
    pin_08.268.in \
    pin_08.268.xml \
    pin_08.269.in \
    pin_08.269.xml \
    pin_08.270.in \
    pin_08.270.xml \
    pin_08.271.in \
    pin_08.271.xml \
    pin_08.272.in \
    pin_08.272.xml \
    pin_08.273.in \
    pin_08.273.xml \
    pin_08.274.in \
    pin_08.274.xml \
    pin_08.275.in \
    pin_08.275.xml \
    pin_08.276.in \
    pin_08.276.xml \
    pin_08.277.in \
    pin_08.277.xml \
    pin_08.278.in \
    pin_08.278.xml \
    pin_08.279.in \
    pin_08.279.xml \
    pin_08.280.in \
    pin_08.280.xml \
    pin_08.281.in \
    pin_08.281.xml \
    pin_08.282.in \
    pin_08.282.xml \
    pin_08.283.in \
    pin_08.283.xml \
    pin_08.284.in \
    pin_08.284.xml \
    pin_08.285.in \
    pin_08.285.xml \
    pin_08.286.in \
    pin_08.286.xml \
    pin_08.287.in \
    pin_08.287.xml \
    pin_08.288.in \
    pin_08.288.xml \
    pin_08.289.in \
    pin_08.289.xml \
    pin_08.290.in \
    pin_08.290.xml \
    pin_08.291.in \
    pin_08.291.xml \
    pin_08.292.in \
    pin_08.292.xml \
    pin_08.293.in \
    pin_08.293.xml \
    pin_08.294.in \
    pin_08.294.xml \
    pin_08.295.in \
    pin_08.295.xml \
    pin_08.296.in \
    pin_08.296.xml \
    pin_08.297.in \
    pin_08.297.xml \
    pin_08.298.in \
    pin_08.298.xml \
    pin_08.299.in \
    pin_08.299.xml \
    pin_08.300.in \
    pin_08.300.xml \
    pin_08.301.in \
    pin_08.301.xml \
    pin_08.302.in \
    pin_08.302.xml \
    pin_08.303.in \
    pin_08.303.xml \
    pin_08.304.in \
    pin_08.304.xml \
    pin_08.305.in \
    pin_08.305.xml \
    pin_08.306.in \
    pin_08.306.xml \
    pin_08.307.in \
    pin_08.307.xml \
    pin_08.308.in \
    pin_08.308.xml \
    pin_08.309.in \
    pin_08.309.xml \
    pin_08.310.in \
    pin_08.310.xml \
    pin_08.311.in \
    pin_08.311.xml \
    pin_08.312.in \
    pin_08.312.xml \
    pin_08.313.in \
    pin_08.313.xml \
    pin_08.314.in \
    pin_08.314.xml \
    pin_08.315.in \
    pin_08.315.xml \
    pin_08.316.in \
    pin_08.316.xml \
    pin_08.317.in \
    pin_08.317.xml \
    pin_08.318.in \
    pin_08.318.xml \
    pin_08.319.in \
    pin_08.319.xml \
    pin_08.320.in \
    pin_08.320.xml \
    pin_08.321.in \
    pin_08.321.xml \
    pin_08.322.in \
    pin_08.322.xml \
    pin_08.323.in \
    pin_08.323.xml \
    pin_08.324.in \
    pin_08.324.xml \
    pin_08.325.in \
    pin_08.325.xml \
    pin_08.326.in \
    pin_08.326.xml \
    pin_08.327.in \
    pin_08.327.xml \
    pin_08.328.in \
    pin_08.328.xml \
    pin_08.329.in \
    pin_08.329.xml \
    pin_08.330.in \
    pin_08.330.xml \
    pin_08.331.in \
    pin_08.331.xml \
    pin_08.332.in \
    pin_08.332.xml \
    pin_08.333.in \
    pin_08.333.xml \
    pin_08.334.in \
    pin_08.334.xml \
    pin_08.335.in \
    pin_08.335.xml \
    pin_08.336.in \
    pin_08.336.xml \
    pin_08.337.in \
    pin_08.337.xml \
    pin_08.338.in \
    pin_08.338.xml \
    pin_08.339.in \
    pin_08.339.xml \
    pin_08.340.in \
    pin_08.340.xml \
    pin_08.341.in \
    pin_08.341.xml \
    pin_08.342.in \
    pin_08.342.xml \
    pin_08.343.in \
    pin_08.343.xml \
    pin_08.344.in \
    pin_08.344.xml \
    pin_08.345.in \
    pin_08.345.xml \
    pin_08.346.in \
    pin_08.346.xml \
    pin_08.346_imp.xsl \
    pin_08.347.in \
    pin_08.347.xml \
    pin_08.347_imp.xsl \
    pin_08.348.in \
    pin_08.348.xml \
    pin_08.348_imp.xsl \
    pin_08.349.in \
    pin_08.349.xml \
    pin_08.350.in \
    pin_08.350.xml \
    pin_08.351.in \
    pin_08.351.xml \
    pin_08.352.in \
    pin_08.352.xml \
    pin_08.353_imp.xsl \
    pin_08.353.in \
    pin_08.353.xml \
    pin_08.354.in \
    pin_08.354.xml \
    pin_08.355.in \
    pin_08.355.xml \
    pin_08.356.in \
    pin_08.356.xml \
    pin_08.357_imp.xsl \
    pin_08.357_imp0.xsl \
    pin_08.357.in \
    pin_08.357.xml \
    pin_08.358_imp.xsl \
    pin_08.358.in \
    pin_08.358.xml \
    pin_08.359.in \
    pin_08.360.in \
    pin_08.360.xml \
    pin_08.361.in \
    pin_08.361.xml \
    pin_08.362.in \
    pin_08.363.in \
    pin_08.363.xml \
    pin_08.364.in \
    pin_08.364.xml \
    pin_08.365.in \
    pin_08.365.xml \
    pin_08.370.in \
    pin_08.370.xml \
    pin_08.371.in \
    pin_08.371.xml \
    pin_08.372.in \
    pin_08.372.xml \
    pin_08.373.in \
    pin_08.373.xml \
    pin_08.374.in \
    pin_08.374.xml \
    pin_08.375.in \
    pin_08.375.xml \
    pin_08.376.in \
    pin_08.376.xml \
    pin_08.377.in \
    pin_08.377.xml \
    pin_08.378.in \
    pin_08.378.xml \
    pin_08.390.in \
    pin_08.390.xml \
    pin_08.391.in \
    pin_08.391.xml \
    pin_08.392.in \
    pin_08.392.xml \
    pin_08.393.in \
    pin_08.393.xml \
    pin_08.394.in \
    pin_08.394.xml \
    pin_08.395.in \
    pin_08.395.xml \
    pin_08.396.in \
    pin_08.397.in \
    pin_08.397.xml \
    pin_08.398.in \
    pin_08.398.xml \
    pin_08.398_imp.xsl \
    pin_08.docs/f.xml \
    pin_08.docs/g.xml \
    pin_08.docs/files.xml \
    pin_08.docs/sub/h.xml \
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
    pin_09.20.in \
    pin_09.20.xml \
    pin_09.21.in \
    pin_09.21.xml \
    pin_09.22.in \
    pin_09.22.xml \
    pin_09.23.in \
    pin_09.23.xml \
    pin_09.24.in \
    pin_09.24.xml \
    pin_09.25.in \
    pin_09.25.xml \
    pin_09.26.in \
    pin_09.26.xml \
    pin_09.27.in \
    pin_09.27.xml \
    pin_09.28.in \
    pin_09.28.xml \
    pin_09.29.in \
    pin_09.30.in \
    pin_09.31.in \
    pin_09.32.in \
    pin_09.33.in \
    pin_09.33.xml \
    pin_09.34.in \
    pin_09.34.xml \
    pin_09.35.in \
    pin_09.35.xml \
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
