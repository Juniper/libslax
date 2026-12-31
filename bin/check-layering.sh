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
# Check that the data library (libnus) doesn't reach up into the
# engine (libpin).  A data file fails if it:
#
#   - includes an engine header;
#   - names a type, struct tag, function or macro declared in an
#     engine header (comments and strings are ignored);
#   - uses a pin_ or PIN_ identifier (libnus files only);
#   - uses a field with one of the engine-era struct prefixes
#     (pn_, pw_, po_, pr_, bi_, ...; libnus files only);
#   - once compiled, has an undefined symbol that an engine object
#     defines.
#
# Usage: check-layering.sh [-s srcdir] [-b builddir] [file ...]
#
# With no files, the data files are libnus/*.[ch] and the engine
# files are libpin/*.[ch].  Given files (names in libpin/), those
# are the data files and the rest of libpin/*.[ch] is the engine.
# The symbol check is skipped for an object that isn't built yet.
# NM picks the nm to use; the default is the one configure found.
#
# Exits 0 when clean, 1 on a violation, 2 on a usage error.
#

usage () {
    echo "usage: $0 [-s srcdir] [-b builddir] [file ...]" 1>&2
    exit 2
}

SRCDIR=`dirname "$0"`/..
BUILDDIR=

while getopts "s:b:" opt; do
    case "$opt" in
    s) SRCDIR="$OPTARG" ;;
    b) BUILDDIR="$OPTARG" ;;
    *) usage ;;
    esac
done
shift `expr $OPTIND - 1`

[ -z "$BUILDDIR" ] && BUILDDIR="$SRCDIR/build"

# Use the nm that configure found, unless NM is set
if [ -z "$NM" ]; then
    NM=`sed -n 's/^NM="\(.*\)"$/\1/p' "$BUILDDIR/libtool" 2>/dev/null`
    [ -z "$NM" ] && NM=nm
fi
PINDIR="$SRCDIR/libpin"

if [ ! -d "$PINDIR" ]; then
    echo "$0: no $PINDIR" 1>&2
    exit 2
fi

WORKDIR=`mktemp -d "${TMPDIR:-/tmp}/check-layering.XXXXXX"` || exit 2
trap 'rm -rf "$WORKDIR"' 0 1 2 15

DATA="$WORKDIR/data"		# Data files, one path per line
ENGINE="$WORKDIR/engine"		# Engine files, one path per line
: > "$DATA"
: > "$ENGINE"

if [ $# -gt 0 ]; then
    for file in "$@"; do
        if [ ! -f "$PINDIR/$file" ]; then
            echo "$0: no $PINDIR/$file" 1>&2
            exit 2
        fi
        echo "$PINDIR/$file" >> "$DATA"
    done
    for path in "$PINDIR"/*.[ch]; do
        grep -qxF "$path" "$DATA" || echo "$path" >> "$ENGINE"
    done
    DATA_OBJDIR="$BUILDDIR/libpin"
    ENGINE_OBJDIR="$BUILDDIR/libpin"
else
    if [ ! -d "$SRCDIR/libnus" ]; then
        echo "$0: no $SRCDIR/libnus; name the data files" 1>&2
        exit 2
    fi
    ls "$SRCDIR"/libnus/*.[ch] > "$DATA"
    ls "$PINDIR"/*.[ch] > "$ENGINE"
    DATA_OBJDIR="$BUILDDIR/libnus"
    ENGINE_OBJDIR="$BUILDDIR/libpin"
fi

STATUS=0

fail () {
    echo "$*"
    STATUS=1
}

#
# Print a C file with comments and string literals blanked out,
# keeping line numbers.
#
strip_c () {
    perl -0777 -pe '
        s{/\*.*?\*/|"(?:\\.|[^"\\\n])*"}{
            my $m = $&; $m =~ s/[^\n]//g; $m
        }gse;
    ' "$1"
}

basename_list () {
    sed 's,.*/,,' "$1"
}

#
# Check 1: includes.  An include of an engine header, by either
# spelling, is a violation.
#
basename_list "$ENGINE" | grep '\.h$' > "$WORKDIR/engine-headers"

while read -r path; do
    perl -ne 'print "$. $2\n"
            if /^\s*#\s*include\s*[<"](libpin\/)?([^\/>"]+)[>"]/' "$path" \
        | while read -r line header; do
            if grep -qxF "$header" "$WORKDIR/engine-headers"; then
                echo "$path:$line: includes engine header $header"
            fi
        done
done < "$DATA" > "$WORKDIR/out-includes"

if [ -s "$WORKDIR/out-includes" ]; then
    cat "$WORKDIR/out-includes"
    STATUS=1
fi

#
# Check 2: engine names.  The list is every function, typedef,
# struct tag, variable and macro declared by an engine header, less
# header guards, names a data header also declares (forward
# typedefs), and the prefixes of libpin's own dependencies (libxo,
# parrotdb, libpsu).
#
declared_names () {
    grep '\.h$' "$1" | while read -r path; do
        strip_c "$path"
    done | perl -0777 -ne '
        s/\\\n/ /g;                      # Join continued lines
        while (s/^[ \t]*#[ \t]*(\w+)(.*)$//m) {
            print "$1\n" if $1 eq "define" && $2 =~ /^\s+(\w+)/
                && $1 !~ /^LIBSLAX_\w+_H$/;
        }

        # Split the depth-0 text into declarations, ending at ";" or "{"
        my ($depth, $decl) = (0, "");
        for my $ch (split(//)) {
            if ($ch eq "{") {
                decl($decl . "{") if $depth == 0;
                $depth += 1;
                $decl = "";
            } elsif ($ch eq "}") {
                $depth -= 1;
            } elsif ($depth == 0 && $ch eq ";") {
                decl($decl);
                $decl = "";
            } elsif ($depth == 0) {
                $decl .= $ch;
            }
        }

        sub decl {
            my ($text) = @_;
            return if $text =~ /^\s*(?:struct|union|enum)\s+\w+\s*$/;
            if ($text =~ /\b(?:struct|union|enum)\s+(\w+)\s*{$/) {
                print "$1\n";              # Tag
            } elsif ($text =~ /\(\s*\*\s*(\w+)\s*\)/) {
                print "$1\n";              # Function pointer
            } elsif ($text =~ /(\w+)\s*\(/) {
                print "$1\n";              # Function
            } elsif ($text =~ /(\w+)\s*(?:\[[^]]*\]\s*)*(?:=.*)?$/s) {
                print "$1\n";              # Typedef or variable
            }
        }
    ' | sort -u
}

declared_names "$DATA" > "$WORKDIR/data-names"
declared_names "$ENGINE" \
    | grep -v '^\(xo\|XO\|pa\|PA\|psu\|PSU\)_' \
    | comm -23 - "$WORKDIR/data-names" > "$WORKDIR/engine-names"

while read -r path; do
    strip_c "$path" | CL_PATH="$path" perl -ne '
        BEGIN {
            open(my $fh, "<", shift @ARGV) or die;
            while (<$fh>) { chomp; $name{$_} = 1; }
            close($fh);
        }
        next if /^\s*#\s*include\b/;
        my %seen;
        for my $word (/\b([A-Za-z_]\w*)\b/g) {
            next unless $name{$word} && !$seen{$word}++;
            print "$ENV{CL_PATH}:$.: names engine identifier $word\n";
        }
    ' "$WORKDIR/engine-names"
done < "$DATA" > "$WORKDIR/out-names"

if [ -s "$WORKDIR/out-names" ]; then
    cat "$WORKDIR/out-names"
    STATUS=1
fi

#
# Check 3: the engine's prefix.  libnus code uses nus_ / NUS_ names,
# so a pin_ or PIN_ identifier in it is a violation even when no
# engine header declares it.  Comments may still point at the engine.
# Skipped when the data files are named, since they're still in
# libpin/ under their old names.
#
if [ $# -eq 0 ]; then
    while read -r path; do
        strip_c "$path" | CL_PATH="$path" perl -ne '
            next if /^\s*#\s*include\b/;
            my %seen;
            for my $word (/\b((?:pin|PIN)_\w*)/g) {
                next if $seen{$word}++;
                print "$ENV{CL_PATH}:$.: uses engine prefix in $word\n";
            }
        '
    done < "$DATA" > "$WORKDIR/out-prefix"

    if [ -s "$WORKDIR/out-prefix" ]; then
        cat "$WORKDIR/out-prefix"
        STATUS=1
    fi
fi

#
# Check 4: old field prefixes.  libnus struct fields carry nus
# prefixes (nn_, nw_, no_, nr_, nbi_, ...), so a word in code with
# one of the prefixes they replaced is a field the rename missed.
# Skipped when the data files are named, like check 3.
#
OLD_PREFIXES='pn|pnm|pns|pnsc|pnsi|pw|pt|pti|pps|po|pof|pol|pop|pos|poxo|pox|pfo|pst|psf|pr|prbs|pak|pae|pmk|pnvt|pnst|pnvs|bi|pnid|pnsid|prid|prsid|pbid|paid|poid'

if [ $# -eq 0 ]; then
    while read -r path; do
        strip_c "$path" | CL_PATH="$path" CL_OLD="$OLD_PREFIXES" perl -ne '
            next if /^\s*#\s*include\b/;
            my %seen;
            for my $word (/\b((?:$ENV{CL_OLD})_\w+)/g) {
                next if $seen{$word}++;
                print "$ENV{CL_PATH}:$.: uses old field name $word\n";
            }
        '
    done < "$DATA" > "$WORKDIR/out-fields"

    if [ -s "$WORKDIR/out-fields" ]; then
        cat "$WORKDIR/out-fields"
        STATUS=1
    fi
fi

#
# Check 6: yangc.  No other library includes a yangc header, and
# libyangc includes no libslax header (yangc the program may).
#
if [ $# -eq 0 ] && [ -d "$SRCDIR/libyangc" ]; then
    ls "$SRCDIR/libyangc"/*.h 2>/dev/null | sed 's,.*/,,' \
        > "$WORKDIR/yangc-headers"

    for dir in libpsu parrotdb libnus libback libbxml libbxslt libpin \
            libslax extensions slaxproc; do
        find "$SRCDIR/$dir" -name '*.[ch]' -print 2>/dev/null
    done | while read -r path; do
        perl -ne 'print "$. $1\n"
                if /^\s*#\s*include\s*[<"](?:libyangc\/|yangc\/)?([^\/>"]+)[>"]/' "$path" \
            | while read -r line header; do
                if grep -qxF "$header" "$WORKDIR/yangc-headers"; then
                    echo "$path:$line: includes yangc header $header"
                fi
            done
    done > "$WORKDIR/out-yangc"

    for path in "$SRCDIR"/libyangc/yc_*.[ch] "$SRCDIR"/libyangc/yangc.h; do
        [ -f "$path" ] || continue
        perl -ne 'print "$.: $_" if /^\s*#\s*include\s*[<"](?:libslax\/|slax(?!config\.h))[^>"]*[>"]/' \
            "$path" | sed "s,^,$path:," | sed 's/$/ (libyangc includes libslax)/'
    done >> "$WORKDIR/out-yangc"

    if [ -s "$WORKDIR/out-yangc" ]; then
        cat "$WORKDIR/out-yangc"
        STATUS=1
    fi
fi

#
# Check 5: symbols.  Find each file's object under objdir, preferring
# libtool's PIC object in .libs.
#
object_of () {
    base=`echo "$2" | sed 's,.*/,,; s,\.c$,,'`
    if [ -f "$1/.libs/$base.o" ]; then
        echo "$1/.libs/$base.o"
    elif [ -f "$1/$base.o" ]; then
        echo "$1/$base.o"
    fi
}

grep '\.c$' "$ENGINE" | while read -r path; do
    obj=`object_of "$ENGINE_OBJDIR" "$path"`
    [ -n "$obj" ] && $NM -g -P "$obj" | awk '$2 != "U" { print $1 }'
done | sort -u > "$WORKDIR/engine-defined"

if [ ! -s "$WORKDIR/engine-defined" ]; then
    echo "$0: no engine symbols from $ENGINE_OBJDIR (not built, or nm failed)" 1>&2
    exit 2
fi

grep '\.c$' "$DATA" | while read -r path; do
    obj=`object_of "$DATA_OBJDIR" "$path"`
    if [ -z "$obj" ]; then
        echo "$path: no object; symbol check skipped" 1>&2
        continue
    fi
    $NM -u -P "$obj" | awk '{ print $1 }' | sort -u \
        | comm -12 - "$WORKDIR/engine-defined" \
        | while read -r sym; do
            echo "$obj: uses engine symbol $sym"
        done
done > "$WORKDIR/out-symbols"

if [ -s "$WORKDIR/out-symbols" ]; then
    cat "$WORKDIR/out-symbols"
    STATUS=1
fi

if [ $STATUS -eq 0 ]; then
    echo "check-layering: `wc -l < "$DATA" | tr -d ' '` data files clean"
fi

exit $STATUS
