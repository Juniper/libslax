#!/bin/sh
#
# Copyright (c) 2026, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.
#
# Phil Shafer, December 2026
#
# Extract the YANG modules from an RFC.  Each block
#
#     <CODE BEGINS> file "name@rev.yang"
#     ...
#     <CODE ENDS>
#
# is written to OUTDIR/name@rev.yang.  The file name may be given as
# file "name" or file="name", and may be on the line after
# <CODE BEGINS>.  Blocks for files that don't end in ".yang" (xsd
# schemas) are skipped.  The RFC's indentation is removed, and the
# page footers, page headers and form feeds are dropped.
#
# Usage: rfc-extract-yang.sh RFC-FILE OUTDIR
#
# Writes only to OUTDIR.
#

if [ $# -ne 2 ]; then
    echo "usage: $0 RFC-FILE OUTDIR" 1>&2
    exit 2
fi

RFC="$1"
OUTDIR="$2"

if [ ! -f "$RFC" ]; then
    echo "$0: no such file: $RFC" 1>&2
    exit 1
fi

mkdir -p "$OUTDIR" || exit 1

awk -v outdir="$OUTDIR" '
function name_of(line,    s) {
    if (match(line, /file[ \t]*=?[ \t]*"[^"]*"/) == 0)
        return ""
    s = substr(line, RSTART, RLENGTH)
    sub(/^[^"]*"/, "", s)
    sub(/"$/, "", s)
    return s
}

function finish() {
    if (outfile != "")
        close(outfile)
    outfile = ""
    state = 0
}

# Blank lines are held back, since they may be page padding
function flush_blanks(    i) {
    if (started) {
        for (i = 0; i < nblank; i++)
            print "" > outfile
    }
    nblank = 0
}

BEGIN {
    state = 0
    nblank = 0
    skiphdr = 0
    rfc_header = "^RFC [0-9]+ .* [0-9][0-9][0-9][0-9][ \t]*$"
}

/<CODE ENDS>/ {
    if (state != 0)
        finish()
    next
}

/<CODE BEGINS>/ {
    finish()
    match($0, /^[ \t]*/)
    indent = RLENGTH
    nblank = 0
    skiphdr = 0
    fname = name_of($0)
    state = (fname == "") ? 1 : 2
    if (state == 2)
        openfile()
    next
}

# State 1: waiting for the file name line
state == 1 {
    if ($0 ~ /^[ \t]*$/)
        next
    fname = name_of($0)
    if (fname == "") {
        state = 0
        next
    }
    state = 2
    openfile()
    next
}

state == 2 {
    if (outfile == "")
        next

    # Page footer: drop the held-back padding, then the form feed
    # and header that follow
    if ($0 ~ /\[Page [0-9]+\][ \t]*$/) {
        nblank = 0
        skiphdr = 1
        next
    }
    if (skiphdr) {
        if ($0 ~ /^\f/ || $0 ~ /^[ \t]*$/ || $0 ~ rfc_header)
            next
        skiphdr = 0
    }
    if ($0 ~ /\f/)
        gsub(/\f/, "")

    if ($0 ~ /^[ \t]*$/) {
        nblank++
        next
    }

    flush_blanks()
    line = $0
    if (substr(line, 1, indent) ~ /^[ \t]*$/)
        line = substr(line, indent + 1)
    print line > outfile
    started = 1
}

function openfile() {
    if (fname ~ /\.yang$/ && fname !~ /\//)
        outfile = outdir "/" fname
    else
        outfile = ""
    started = 0
    if (outfile != "")
        printf "" > outfile
}
' "$RFC"

exit $?
