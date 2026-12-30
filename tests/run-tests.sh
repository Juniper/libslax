#!/bin/sh
# $Id$
#
# Copyright 2016-2025, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.
#

GOODDIR=${SRCDIR}/saved
S2O="sed 1,/@@/d"
ECHO=/bin/echo

run () {
    cmd="$1"

    if [ "$DOC" = doc ]; then
        ${ECHO} "   - $cmd"
    else
        if [ ! -z ${TEST_VERBOSE} ]; then
            ${ECHO} "   - $cmd"
	fi
	# We need to eval to handle "&&" in commands
        eval $cmd
    fi
}

info () {
    ${ECHO} "$@"
}

#
# Resolve a libtool-wrapped program to the real binary under .libs/.
# The wrapper script sets up the library path so an uninstalled shared
# library is found; a checker like valgrind needs to run against the
# real binary instead, or it just checks the shell running the wrapper.
# Only used when -B is given, since running the wrapper directly is
# otherwise the safer default (see run_binary).
#
find_binary () {
    local bin=$1
    local alt

    case "$bin" in
         */*)
            alt=`echo "$bin" | sed -E -e 's:/([^/]*)$:/.libs/\1:'`
            ;;
    
        *)
            alt=".libs/$bin"
            ;;
    esac

    if [ -x "$alt" ]; then
        bin="$alt"
    fi
    echo "$bin"
}

run_binary () {
    local prog=$1 ; shift
    if [ -n "${USE_LIBS_BINARY}" ]; then
        prog=`find_binary $prog`
    fi
    run "${CHECKER:+$CHECKER }$prog $@"

    if [ -n "${TEST_LEAKS}" -a "$DOC" != doc ]; then
        leak_check "$prog" "$*"
    fi
}

#
# Run a program a second time under the MacOS leaks(1) tool, after
# its normal run.  "args" is the argument string given to run_binary,
# including redirections; those are stripped, since the leaks report
# and the program's output share stdout.  The report goes next to the
# program's stdout file: "out/foo.out" gives "out/foo.leaks" and
# "out/foo.out3" gives "out/foo.leaks3".  With no stdout redirection,
# the last argument (the output file) is used.  leaks needs the real
# binary (not the libtool wrapper) and the installed libraries.
#
leak_check () {
    local prog=`find_binary $1`
    local args="$2"
    local target log rc sum

    target=`${ECHO} "$args" | sed -n 's/.*[^0-9]> *\([^ ]*\).*/\1/p'`
    args=`${ECHO} "$args" | sed -E 's/ *[0-9]*[<>].*$//'`
    if [ -z "$target" ]; then
        target=`${ECHO} "$args" | awk '{ print $NF }'`
    fi

    case "$target" in
        *.out*)
            log="${target%.out*}.leaks${target##*.out}"
            ;;

        *)
            log="$target.leaks"
            ;;
    esac

    eval "${LEAKS} ${LEAKS_OPTS} -atExit -- $prog $args" \
        < /dev/null > "$log" 2>&1
    rc=$?

    if [ $rc -eq 1 ]; then
        sum=`grep 'total leaked bytes' "$log" | head -1`
        ${ECHO} "*** $log: LEAK: $sum"
        record "$log" "leaked: $sum"
    elif [ $rc -ne 0 ]; then
        ${ECHO} "*** $log: leaks exited $rc"
        record "$log" "leaks exited $rc"
    fi
}

Exists () {
    if [ -f $1 ]; then
	true
    else
	false
    fi
}

# Report verbs, usable from any Makefile.am (see tests/report.mk):
#   check-diff SAVED OUT [DIFF-OPTIONS]
#   check-diffs SAVED_BASE OUT_BASE [STATUS]
#   record PATH [REASON ...]
#   report-start
#   report-finish

record () {
    local path="$1" ; shift

    if [ -z "${REPORT_FILE}" ]; then
        return 0
    fi

    if [ $# -gt 0 ]; then
        ${ECHO} "${REPORT_PATH}${path}: $*" >> "${REPORT_FILE}"
    else
        ${ECHO} "${REPORT_PATH}${path}" >> "${REPORT_FILE}"
    fi
}

check_diff () {
    local saved="$1"
    local out="$2"
    local opts="${3:--Nu}"
    local output rc

    if [ "$DOC" = doc ]; then
        ${ECHO} "diff $opts $saved $out | ${S2O}"
        return 0
    fi

    output=`diff $opts "$saved" "$out"`
    rc=$?
    if [ $rc -ne 0 ]; then
        if [ ! -z "$output" ]; then
            printf '%s\n' "$output" | eval "${S2O}"
        fi
        record "$out"
    fi
}

check_status () {
    local status="$1"
    local out="$2"

    case "$status" in
    ''|*[!0-9]*)
        return 0
        ;;
    esac

    if [ "$status" -gt 128 ]; then
        ${ECHO} "*** $out: killed by signal `expr $status - 128`"
        record "$out" "killed by signal `expr $status - 128`"
    elif [ "$status" -ge 126 ]; then
        ${ECHO} "*** $out: could not run (status $status)"
        record "$out" "could not run (status $status)"
    fi
}

check_diffs () {
    check_diff "$1.out" "$2.out"
    check_diff "$1.err" "$2.err"
    if [ $# -gt 2 ]; then
        check_status "$3" "$2"
    fi
}

report_start () {
    if [ -z "${REPORT_FILE}" ]; then
        ${ECHO} "report-start: REPORT_FILE is not set" 1>&2
        return 0
    fi

    cp /dev/null "${REPORT_FILE}"
}

report_finish () {
    local count

    if [ -z "${REPORT_FILE}" ]; then
        ${ECHO} "report-finish: REPORT_FILE is not set" 1>&2
        return 0
    fi

    if [ -s "${REPORT_FILE}" ]; then
        count=`wc -l < "${REPORT_FILE}" | tr -d ' '`
        ${ECHO} ""
        ${ECHO} "*** ${count} test failure(s), listed in" \
            "`basename ${REPORT_FILE}`:"
        cat "${REPORT_FILE}"
    else
        ${ECHO} "--- no test failures ---"
    fi
}

run_tests () {
    oname=$name.$ds
    out=out/$oname
    ${ECHO} -n "... $test ... $name ... $ds ..."
    run_binary "./$test" "$data input $input > $out.out 2> $out.err"
    ${ECHO} "    done"

    check_diffs "${SRCDIR}/saved/$oname" "out/$oname"
}

run_one_test () {
    oname=$base
    out=out/$oname
    ${ECHO} -n "... $test ... "
    run_binary "./$test" "$data </dev/null > $out.out 2> $out.err"
    ${ECHO} "    done"

    check_diffs "${SRCDIR}/saved/$oname" "out/$oname"
}

do_run_tests () {
    mkdir -p out

    for test in ${TESTS}; do
	base=`basename $test .test`

	input_files=`echo ${SRCDIR}/${base}*.in`
	if Exists $input_files; then
	    for input in $input_files; do
                if [ -f $input ]; then
		    name=`basename $input .in`
		    ds=1
		    grep '^#' $input | while read comment data ; do
		        run_tests
		        ds=`expr $ds + 1`
		    done
	        fi
	    done
        else
	    run_one_test
	fi
    done
}

accept_file () {
    if ! cmp -s $*; then
        echo "... $1 ..."
        run "cp $*"
    fi
}

accept_tests () {
    oname=$1

    accept_file out/$oname.out ${SRCDIR}/saved/$oname.out
    accept_file out/$oname.err ${SRCDIR}/saved/$oname.err
}

accept_one_test () {
    oname=$1

    accept_file out/$oname.out ${SRCDIR}/saved/$oname.out
    accept_file out/$oname.err ${SRCDIR}/saved/$oname.err
}

do_accept () {
    for test in ${TESTS}; do
	base=`basename $test .test`

	input_files=`echo ${SRCDIR}/${base}*.in`
	if Exists $input_files; then
	    for input in $input_files; do
                if [ -f $input ]; then
		    name=`basename $input .in`
		    ds=1
		    grep '^#' $input | while read comment data ; do
		        accept_tests $name.$ds
		        ds=`expr $ds + 1`
		    done
	        fi
	    done
	else
	    accept_one_test $base
	fi
    done
}

#
# Run a set of pre-converted .xsl files against their matching .xml inputs.
#
# Each .xsl is named test-{base}-{NN}.xsl; the XML input is
# ${BASEDIR}/test-{base}.xml (the trailing -NN is stripped to find it).
# We use pin_08.test as the runner since it accepts an XSLT file directly
# via "input <xsl>" and an XML document via "xml <xml>".
#
# Output lands in out/core/; saved references live in ${SRCDIR}/saved/core/.
#
do_run_slax () {
    mkdir -p out/core
    absbasedir=`cd "${BASEDIR}" && pwd`

    for file in ${TESTS}; do
	EXT=`echo $file | sed -E 's:.*\.([^\./]*)$:\1:'`

	base=`basename $file .$EXT`

	basedata=`echo $base | sed 's/-[0-9]*$//'`
	xmlfile=${absbasedir}/${basedata}.xml

	if [ ! -f "$xmlfile" ]; then
	    info "... skipping $base (no xml: $xmlfile)"
	    continue
	fi

	oname=core/${base}
	out=out/${oname}

	${ECHO} -n "... ${base} ..."
	run_binary "./pin_08.test" "input ${file} xml ${xmlfile} quiet dump clean \
	    > ${out}.out 2> ${out}.err"
	${ECHO} "    done"

	check_diff ${SRCDIR}/saved/${oname}.out ${out}.out
	check_diff ${SRCDIR}/saved/${oname}.err ${out}.err
    done
}

do_accept_slax () {
    mkdir -p ${SRCDIR}/saved/core

    for file in ${TESTS}; do
	base=`basename $file .xsl`
	oname=core/${base}

	accept_file out/${oname}.out ${SRCDIR}/saved/${oname}.out
	accept_file out/${oname}.err ${SRCDIR}/saved/${oname}.err
    done
}

# Run one core test case: the default pass (.xsl/.slax2/.out/.err)
# and the "--rtfs" pass, whose files carry a "3" suffix
# (.xsl3/.slax3/.out3/.err3).
core_one () {
    local slaxfile=$1 xmlfile=$2 base=$3
    local fix='s/\(Unimplemented block at\).*\(preproc.c\):.*/\1 \2/'

    run_binary "${SLAXPROC}" "${SLAXOPTS} --slax-to-xslt $slaxfile out/$base.xsl"
    check_diff ${SRCDIR}/saved/$base.xsl out/$base.xsl -Nbu
    run_binary "${SLAXPROC}" "${SLAXOPTS} --xslt-to-slax --write-version 1.2 out/$base.xsl out/$base.slax2"
    check_diff ${SRCDIR}/saved/$base.slax2 out/$base.slax2 -Nbu
    run_binary "${SLAXPROC}" "${SLAXOPTS} --run --indent --exslt $slaxfile $xmlfile > out/$base.out 2> out/$base.err"
    run "sed -i.bak '$fix' out/$base.err"
    check_diff ${SRCDIR}/saved/$base.out out/$base.out
    check_diff ${SRCDIR}/saved/$base.err out/$base.err

    run_binary "${SLAXPROC}" "${SLAXOPTS} --rtfs --slax-to-xslt $slaxfile out/$base.xsl3"
    check_diff ${SRCDIR}/saved/$base.xsl3 out/$base.xsl3 -Nbu
    run_binary "${SLAXPROC}" "${SLAXOPTS} --rtfs --xslt-to-slax --write-version 1.2 out/$base.xsl3 out/$base.slax3"
    check_diff ${SRCDIR}/saved/$base.slax3 out/$base.slax3 -Nbu
    run_binary "${SLAXPROC}" "${SLAXOPTS} --rtfs --run --indent --exslt $slaxfile $xmlfile > out/$base.out3 2> out/$base.err3"
    run "sed -i.bak '$fix' out/$base.err3"
    check_diff ${SRCDIR}/saved/$base.out3 out/$base.out3
    check_diff ${SRCDIR}/saved/$base.err3 out/$base.err3
}

do_run_core () {
    mkdir -p out

    for xmlfile in ${SRCDIR}/*.xml; do
        [ -f "$xmlfile" ] || continue
        basedata=`basename "$xmlfile" .xml`
        for slaxfile in ${SRCDIR}/${basedata}-*.slax; do
            [ -f "$slaxfile" ] || continue
            base=`basename "$slaxfile" .slax`
            info "... $base ..."
            core_one "$slaxfile" "$xmlfile" "$base"
        done
    done
}

do_accept_core () {
    mkdir -p ${SRCDIR}/saved

    for xmlfile in ${SRCDIR}/*.xml; do
        [ -f "$xmlfile" ] || continue
        basedata=`basename "$xmlfile" .xml`
        for slaxfile in ${SRCDIR}/${basedata}-*.slax; do
            [ -f "$slaxfile" ] || continue
            base=`basename "$slaxfile" .slax`
            accept_file out/$base.xsl ${SRCDIR}/saved/$base.xsl
            accept_file out/$base.slax2 ${SRCDIR}/saved/$base.slax2
            accept_file out/$base.out ${SRCDIR}/saved/$base.out
            accept_file out/$base.err ${SRCDIR}/saved/$base.err
            accept_file out/$base.xsl3 ${SRCDIR}/saved/$base.xsl3
            accept_file out/$base.slax3 ${SRCDIR}/saved/$base.slax3
            accept_file out/$base.out3 ${SRCDIR}/saved/$base.out3
            accept_file out/$base.err3 ${SRCDIR}/saved/$base.err3
        done
    done
}

do_run_pin () {
    mkdir -p out

    for xmlfile in ${SRCDIR}/*.xml; do
        [ -f "$xmlfile" ] || continue
        basedata=`basename "$xmlfile" .xml`
        for slaxfile in ${SRCDIR}/${basedata}-*.slax; do
            [ -f "$slaxfile" ] || continue
            base=`basename "$slaxfile" .slax`
            info "... $base (pin) ..."
            run_binary "${SLAXPROC}" "${SLAXOPTS} --pin $slaxfile $xmlfile > out/$base.pin.out 2> out/$base.pin.err"
            check_diff ${SRCDIR}/saved/$base.pin.out out/$base.pin.out
            check_diff ${SRCDIR}/saved/$base.pin.err out/$base.pin.err

            # A "$base.pin-opts" file gives options for a second run
            [ -f ${SRCDIR}/$base.pin-opts ] || continue
            popts=`cat ${SRCDIR}/$base.pin-opts`
            info "... $base (pin $popts) ..."
            run_binary "${SLAXPROC}" "${SLAXOPTS} --pin $popts $slaxfile $xmlfile > out/$base.pin-opts.out 2> out/$base.pin-opts.err"
            check_diff ${SRCDIR}/saved/$base.pin-opts.out out/$base.pin-opts.out
            check_diff ${SRCDIR}/saved/$base.pin-opts.err out/$base.pin-opts.err
        done
    done
}

do_accept_pin () {
    mkdir -p ${SRCDIR}/saved

    for xmlfile in ${SRCDIR}/*.xml; do
        [ -f "$xmlfile" ] || continue
        basedata=`basename "$xmlfile" .xml`
        for slaxfile in ${SRCDIR}/${basedata}-*.slax; do
            [ -f "$slaxfile" ] || continue
            base=`basename "$slaxfile" .slax`
            accept_file out/$base.pin.out ${SRCDIR}/saved/$base.pin.out
            accept_file out/$base.pin.err ${SRCDIR}/saved/$base.pin.err
            [ -f ${SRCDIR}/$base.pin-opts ] || continue
            accept_file out/$base.pin-opts.out ${SRCDIR}/saved/$base.pin-opts.out
            accept_file out/$base.pin-opts.err ${SRCDIR}/saved/$base.pin-opts.err
        done
    done
}

#
# yangc tests.  In ${SRCDIR}, "NAME.yang" (with optional "NAME.opts")
# is compiled to out/NAME.ydb, and "NAME-TAG.xml" (with optional
# "NAME-TAG.opts") is validated against the schema of the longest NAME
# that has a NAME.yang.  Options for the compiler come from the
# environment variable YANGC_OPTS.
#
yangc_schema_of () {
    local base=$1

    while :; do
        case "$base" in
        *-*) base=${base%-*} ;;
        *) return 1 ;;
        esac
        if [ -f ${SRCDIR}/$base.yang ]; then
            echo $base
            return 0
        fi
    done
}

yangc_read_opts () {
    if [ -f "$1" ]; then
        # One line, so the options survive eval in leak_check
        tr '\n' ' ' < "$1"
    fi
}

yangc_corrupt () {
    local base=$1 kind off

    for kind in `cat ${SRCDIR}/$base.corrupt`; do
        cp out/$base.ydb out/$base-$kind.ydb

        # The schema header is found by its magic number
        off=`LC_ALL=C grep -abo BDCY out/$base.ydb | head -1 | cut -d: -f1`
        case $kind in
        truncate) head -c 100000 out/$base.ydb > out/$base-$kind.ydb ;;
        magic) printf 'XXXX' | dd of=out/$base-$kind.ydb bs=1 seek=$off conv=notrunc 2> /dev/null ;;
        version) printf '\077\000\000\000' | dd of=out/$base-$kind.ydb bs=1 seek=$(($off + 4)) conv=notrunc 2> /dev/null ;;
        esac
        run_binary "${YANGC}" "--dump-db out/$base-$kind.ydb > out/$base-$kind.out 2> out/$base-$kind.err"
        check_diff ${SRCDIR}/saved/$base-$kind.out out/$base-$kind.out
        check_diff ${SRCDIR}/saved/$base-$kind.err out/$base-$kind.err
    done
}

do_run_yangc () {
    local yangfile xmlfile base schema opts

    mkdir -p out

    for yangfile in ${SRCDIR}/*.yang; do
        [ -f "$yangfile" ] || continue
        base=`basename "$yangfile" .yang`
        opts=`yangc_read_opts ${SRCDIR}/$base.opts`
        info "... $base ..."
        run_binary "${YANGC}" "${YANGC_OPTS} $opts -o out/$base.ydb $yangfile > out/$base.out 2> out/$base.err"
        check_diff ${SRCDIR}/saved/$base.out out/$base.out
        check_diff ${SRCDIR}/saved/$base.err out/$base.err

        # A NAME.dump marker reads the db back in a second process
        if [ -f ${SRCDIR}/$base.dump ]; then
            run_binary "${YANGC}" "--dump-db out/$base.ydb > out/$base.db.out 2> out/$base.db.err"
            check_diff ${SRCDIR}/saved/$base.db.out out/$base.db.out
            check_diff ${SRCDIR}/saved/$base.db.err out/$base.db.err
        fi

        # A NAME.corrupt marker lists damage to make: truncate, magic,
        # version.  Each damaged copy must be refused.
        if [ -f ${SRCDIR}/$base.corrupt ]; then
            yangc_corrupt $base
        fi
    done

    for xmlfile in ${SRCDIR}/*-*.xml; do
        [ -f "$xmlfile" ] || continue
        base=`basename "$xmlfile" .xml`
        schema=`yangc_schema_of $base` || continue
        opts=`yangc_read_opts ${SRCDIR}/$base.opts`
        info "... $base ..."
        run_binary "${YANGC}" "validate -s out/$schema.ydb $opts $xmlfile > out/$base.out 2> out/$base.err"
        check_diff ${SRCDIR}/saved/$base.out out/$base.out
        check_diff ${SRCDIR}/saved/$base.err out/$base.err

        # The same data read into libnus must give the same results
        run_binary "${YANGC}" "validate -s out/$schema.ydb --input nus $opts $xmlfile > out/$base.nus.out 2> out/$base.nus.err"
        check_diff ${SRCDIR}/saved/$base.out out/$base.nus.out
        check_diff ${SRCDIR}/saved/$base.err out/$base.nus.err
    done

    # NAME-TAG.edit is an edit-config request, applied by "yangc edit"
    for xmlfile in ${SRCDIR}/*-*.edit; do
        [ -f "$xmlfile" ] || continue
        base=`basename "$xmlfile" .edit`
        schema=`yangc_schema_of $base` || continue
        opts=`yangc_read_opts ${SRCDIR}/$base.opts`
        info "... $base ..."
        run_binary "${YANGC}" "edit -s out/$schema.ydb $opts $xmlfile > out/$base.out 2> out/$base.err"
        check_diff ${SRCDIR}/saved/$base.out out/$base.out
        check_diff ${SRCDIR}/saved/$base.err out/$base.err
    done
}

do_accept_yangc () {
    local yangfile xmlfile base kind

    mkdir -p ${SRCDIR}/saved

    for yangfile in ${SRCDIR}/*.yang; do
        [ -f "$yangfile" ] || continue
        base=`basename "$yangfile" .yang`
        accept_file out/$base.out ${SRCDIR}/saved/$base.out
        accept_file out/$base.err ${SRCDIR}/saved/$base.err
        if [ -f ${SRCDIR}/$base.dump ]; then
            accept_file out/$base.db.out ${SRCDIR}/saved/$base.db.out
            accept_file out/$base.db.err ${SRCDIR}/saved/$base.db.err
        fi
        if [ -f ${SRCDIR}/$base.corrupt ]; then
            for kind in `cat ${SRCDIR}/$base.corrupt`; do
                accept_file out/$base-$kind.out ${SRCDIR}/saved/$base-$kind.out
                accept_file out/$base-$kind.err ${SRCDIR}/saved/$base-$kind.err
            done
        fi
    done

    for xmlfile in ${SRCDIR}/*-*.xml; do
        [ -f "$xmlfile" ] || continue
        base=`basename "$xmlfile" .xml`
        yangc_schema_of $base > /dev/null || continue
        accept_file out/$base.out ${SRCDIR}/saved/$base.out
        accept_file out/$base.err ${SRCDIR}/saved/$base.err
    done

    for xmlfile in ${SRCDIR}/*-*.edit; do
        [ -f "$xmlfile" ] || continue
        base=`basename "$xmlfile" .edit`
        yangc_schema_of $base > /dev/null || continue
        accept_file out/$base.out ${SRCDIR}/saved/$base.out
        accept_file out/$base.err ${SRCDIR}/saved/$base.err
    done
}

do_run_one_core () {
    slaxfile=$1
    [ -f "$slaxfile" ] || slaxfile=${SRCDIR}/$1
    [ -f "$slaxfile" ] || { echo "not found: $1" >&2; return 1; }
    base=`basename "$slaxfile" .slax`
    basedata=`echo "$base" | sed 's/-[0-9]*$//'`
    xmlfile=${SRCDIR}/${basedata}.xml
    mkdir -p out
    info "... $base ..."
    core_one "$slaxfile" "$xmlfile" "$base"
}

do_run_one_slax () {
    local slaxproc=${SLAXPROC:-../../slaxproc/slaxproc}
    for file in "$@"; do
	EXT=`echo $file | sed -E 's:.*\.([^\./]*)$:\1:'`

	base=`basename $file .EXT`

	basedata=`echo $base | sed 's/-[0-9]*$//'`
	xmlfile=${BASEDIR}/${basedata}.xml

	oname=core/${base}
	out=${OUTDIR:-out}/${oname}
	rfile=${file}

	if [ "$EXT" = "slax" ]; then
	    run_binary "$SLAXPROC}" "${SLAXOPTS} -x $file > $out.xsl"
	    rfile=$out.xsl
	fi

	${ECHO} -n "... ${base} ..."
	run "./pin_08.test input ${tfile} xml ${xmlfile} quiet dump clean \
	    > ${out}.out 2> ${out}.err"
	${ECHO} "    done"

	check_diff ${SRCDIR}/saved/${oname}.out ${out}.out
	check_diff ${SRCDIR}/saved/${oname}.err ${out}.err
    done
}

#
# Most .xsl scripts share their basename with their XML input file
# (metric.xsl / metric.xml), but several XSLTMark benchmark scripts
# reuse a differently-named input across many scripts (identity.xsl
# and stringsort.xsl both run against db1000.xml) -- this table
# encodes those exceptions. Anything not listed here falls through
# to the default "$base.xml" case.
#
reuse_input_name () {
    case "$dir/$base" in
        XSLTMark/alphabetize|XSLTMark/avts|XSLTMark/creation|XSLTMark/dbtail|\
        XSLTMark/decoy|XSLTMark/encrypt|XSLTMark/functions|XSLTMark/patterns|\
        XSLTMark/prettyprint)
            input_name=db100.xml ;;
        XSLTMark/identity|XSLTMark/stringsort)
            input_name=db1000.xml ;;
        XSLTMark/dbonerow)
            input_name=db10000.xml ;;
        XSLTMark/attsets|XSLTMark/chart|XSLTMark/total)
            input_name=chart.xml ;;
        XSLTMark/backwards|XSLTMark/game)
            input_name=game.xml ;;
        XSLTMark/reverser)
            input_name=gettysburg.xml ;;
        XSLTMark/summarize)
            input_name=queens.xsl ;;
        XSLTMark/xslbench2|XSLTMark/xslbench3)
            input_name=xslbenchdream.xml ;;
        *)
            input_name=$base.xml ;;
    esac
}

# Resolve $input_name to an actual path: shared XSLTMark benchmark
# fixtures (db100.xml, db1000.xml, ...) live flat under $SRCDIR;
# an $SRCDIR/$dir override comes next; the $TESTDIR copy shipped
# alongside the source .xsl is the final fallback. If none exist
# (e.g. db10000.xml, which is only generated on-demand by
# XSLTMark/dbgen.pl when Perl is available), $input is left empty
# and the caller skips the run/diff step, same as today.
reuse_find_input () {
    reuse_input_name

    if [ -f ${SRCDIR}/$input_name ]; then
        input=${SRCDIR}/$input_name
    elif [ -f ${SRCDIR}/$dir/$input_name ]; then
        input=${SRCDIR}/$dir/$input_name
    elif [ -f ${TESTDIR}/$dir/$input_name ]; then
        input=${TESTDIR}/$dir/$input_name
    else
        input=
    fi
}

reuse_test_two () {
    run_binary "${SLAXPROC}" "${F13} out/$dir/$base.slax out/$dir/$base.slax3"
    run_binary "${SLAXPROC}" "${F12} out/$dir/$base.slax3 out/$dir/$base.slax4"
    run_binary "${SLAXPROC}" "${F13} out/$dir/$base.slax4 out/$dir/$base.slax5"

    output=`diff -Nu out/$dir/$base.slax3 out/$dir/$base.slax5`
    rc=$?
    if [ $rc -ne 0 ]; then
        if [ ! -z "$output" ]; then
            printf '%s\n' "$output" | eval "${S2O}"
        fi
        record "out/$dir/$base.slax5" "round-trip mismatch (slax3 vs slax5)"
    fi
}

run_reuse_test () {
    ${ECHO} "... $test ... (reuse) ..."
    mkdir -p out/$dir

    run_binary "${SLAXPROC}" "${X2S} ${TESTDIR}/$test out/$dir/$base.slax"
    run_binary "${SLAXPROC}" "${S2X} out/$dir/$base.slax out/$dir/$base.xsl2"
    check_diff "${SRCDIR}/saved/$dir/$base.slax" "out/$dir/$base.slax"
    check_diff "${SRCDIR}/saved/$dir/$base.xsl2" "out/$dir/$base.xsl2"

    reuse_test_two

    reuse_find_input
    if [ -n "$input" ]; then
        run_binary "${SLAXPROC}" "${SRUN} out/$dir/$base.slax $input > out/$dir/$base.out 2> out/$dir/$base.err"

        if [ -f ${SRCDIR}/saved/$dir/$base.out ]; then
            baseline=${SRCDIR}/saved/$dir/$base
        else
            baseline=${TESTDIR}/$dir/$base
        fi

        check_diffs "$baseline" "out/$dir/$base"
    fi
}

do_run_reuse () {
    for test in ${TESTS}; do
        base=`basename $test .xsl`
        dir=`dirname $test`
        run_reuse_test
    done
}

accept_reuse_test () {
    mkdir -p ${SRCDIR}/saved/$dir

    accept_file out/$dir/$base.slax ${SRCDIR}/saved/$dir/$base.slax
    accept_file out/$dir/$base.xsl2 ${SRCDIR}/saved/$dir/$base.xsl2

    if [ -f out/$dir/$base.out ]; then
        accept_file out/$dir/$base.out ${SRCDIR}/saved/$dir/$base.out
        accept_file out/$dir/$base.err ${SRCDIR}/saved/$dir/$base.err
    fi
}

do_accept_reuse () {
    for test in ${TESTS}; do
        base=`basename $test .xsl`
        dir=`dirname $test`
        accept_reuse_test
    done
}

#
# pa and xi tests do not work on linux yet
#
case `uname`-`basename $PWD` in
    Linux-pa|Linux-xi) exit 0;;
esac

while [ $# -gt 0 ]
do
    case "$1" in
    -b) BASEDIR=$2; shift;;
    -B) USE_LIBS_BINARY=1;;
    -d) SRCDIR=$2; shift;;
    -D) DOC=doc;;
    -o) OUTDIR=$2; shift;;
    -C) CHECKER=$2; shift;;
    -L) TEST_LEAKS=1;;
    -s) SLAXPROC=$2; shift;;
    -y) YANGC=$2; shift;;
    -S) SLAXOPTS=$2; shift;;
    -v) S2O=cat;;
    -V) TEST_VERBOSE=1;;
    -*) echo "unknown option" >&2; exit;;
    *) break;;
    esac
    shift
done

verb=$1
shift

# TEST_LEAKS (or -L) runs each program again under leaks(1); see leak_check
LEAKS=${LEAKS:-leaks}
LEAKS_OPTS=${LEAKS_OPTS:--quiet}
if [ -n "${TEST_LEAKS}" ] && ! command -v ${LEAKS} > /dev/null 2>&1; then
    ${ECHO} "TEST_LEAKS: '${LEAKS}' not found; leak checks disabled" 1>&2
    TEST_LEAKS=
fi

# Options for the "run-reuse" verb, driven from tests/reuse/Makefile.am;
# run_binary supplies ${CHECKER} and ${SLAXPROC}
WIDTH=${WIDTH:-80}
TEST_VERSION=${TEST_VERSION:-1.3}
F13="${SPDEBUG} --format --write-version ${TEST_VERSION} --width ${WIDTH}"
F12="${SPDEBUG} --format --write-version 1.2"
S2X="${SPDEBUG} --slax-to-xslt"
X2S="${SPDEBUG} --xslt-to-slax --write-version 1.2"
SRUN="${SPDEBUG} --run"

case $verb in
    run)
        TESTS="$@"
        do_run_tests
    ;;
    run-all)
        TESTS=`echo *test`
        do_run_tests
    ;;

    accept)
        TESTS="$@"
        do_accept
    ;;

    accept-all)
        TESTS=`echo *test`
        do_accept
    ;;

    run-core)
        do_run_core
    ;;

    accept-core)
        do_accept_core
    ;;

    run-pin)
        do_run_pin
    ;;

    accept-pin)
        do_accept_pin
    ;;

    run-yangc)
        do_run_yangc
    ;;

    accept-yangc)
        do_accept_yangc
    ;;

    run-one-core)
        do_run_one_core "$1"
    ;;

    run-one-slax)
        do_run_one_slax "$@"
    ;;

    run-slax)
        TESTS="$@"
        do_run_slax
    ;;

    accept-slax)
        TESTS="$@"
        do_accept_slax
    ;;

    run-reuse)
        TESTS="$@"
        do_run_reuse
    ;;

    accept-reuse)
        TESTS="$@"
        do_accept_reuse
    ;;

    check-diff)
        check_diff "$@"
    ;;

    check-diffs)
        check_diffs "$@"
    ;;

    record)
        record "$@"
    ;;

    report-start)
        report_start
    ;;

    report-finish)
        report_finish
    ;;

    *)
        ${ECHO} "unknown verb: $verb" 1>&2
	;;
esac

exit 0
