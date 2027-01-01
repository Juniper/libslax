.. _libslax software:

========================
The libslax Distribution
========================

SLAX is available as an open-source project with the "New BSD"
license.  Current releases, source code, documentation, and support
materials can be downloaded from:

    https://github.com/Juniper/libslax

The libslax Library
-------------------

The core of the distribution is the libslax library, which
incorporates a SLAX parser to read SLAX files, a SLAX writer to write
SLAX files, a debugger, a profiler, and a commandline tool.

The reader turns a SLAX source file into an XSLT tree (xmlDocPtr)
using the xsltSetLoaderFunc() hook.  The writer turns an XSLT tree
(xmlDocPtr) into a file containing SLAX statements.

To support SLAX in your application, link with libslax and call the
libslax initializer function::

    #include <libslax/slax.h>

    slaxEnable(1);

.. _slaxproc:

slaxproc: The SLAX Processor
----------------------------

The SLAX software distribution contains a library (libslax) and a
command line tool (slaxproc).  The command line tool can be used to
convert between XSLT and SLAX syntax, as well as run stylesheets and
check syntax.

::

  Usage: slaxproc [mode] [options] [script] [files]
    Modes:
        --check OR -c: check syntax and content for a SLAX script
        --format OR -F: format (pretty print) a SLAX script
        --json-to-xml: Turn JSON data into XML
        --run OR -r: run a SLAX script (the default mode)
        --show-select: show XPath selection from the input document
        --show-variable: show contents of a global variable
        --slax-to-xslt OR -x: turn SLAX into XSLT
        --stream OR -P: run a script through the pin streaming engine
        --xml-to-json: turn XML into JSON
        --xml-to-yaml: turn XML into YAML
        --xpath <xpath> OR -X <xpath>: select XPath data from input
        --xslt-to-slax OR -s: turn XSLT into SLAX

    Options:
        --debug OR -d: enable the SLAX/XSLT debugger
        --empty OR -E: give an empty document for input
        --encoding <name>: specifies the input document encoding
        --exslt OR -e: enable the EXSLT library
        --expression <expr>: convert an expression
        --help OR -h: display this help message
        --html OR -H: Parse input data as HTML
        --ignore-arguments: Do not process any further arguments
        --include <dir> OR -I <dir>: search directory for includes/imports
        --indent OR -g: indent output ala output-method/indent
        --indent-width <num>: Number of spaces to indent (for --format, JSON, --stream)
        --input <file> OR -i <file>: take input from the given file
        --json: make json output, similar to  'output-method json'
        --json-tagging: tag json-style input with the 'json' attribute
        --keep-text: mini-templates should not discard text
        --lib <dir> OR -L <dir>: search directory for extension libraries
        --log <file>: use given log file
        --mini-template <code> OR -m <code>: wrap template code in a script
        --name <file> OR -n <file>: read the script from the given file
        --no-json-types: do not insert 'type' attribute for --json-to-xml
        --no-randomize: do not initialize the random number generator
        --no-tty: do not fall back to stdin for tty io
        --output <file> OR -o <file>: make output into the given file
        --param <name> <value> OR -a <name> <value>: pass parameters
        --partial OR -p: allow partial SLAX input to --slax-to-xslt
        --profile <file>: run profiler and save output to given file
        --profile-fixed: report profile timings as 42 (for testing)
        --profile-mode <mode>: enable profiler mode ('brief', 'wall', 'callgraph', or 'flamegraph')
        --slax-output OR -S: Write the result using SLAX-style XML (braces, etc)
        --trace <file> OR -t <file>: write trace data to a file
        --verbose OR -v: enable debugging output (slaxLog())
        --version OR -V: show version information (and exit)
        --version-only: show version information line (and exit)
        --want-parens: emit parens for control statements even for V1.3+
        --width <num>: Target line length before wrapping (for --format)
        --write-version <version> OR -w <version>: write in version

  Project libslax home page: https://github.com/Juniper/libslax

To use slaxproc to convert a SLAX file to XSLT::

    $ slaxproc -x mine.slax new.xsl

To convert an XSLT file to SLAX::

    $ slaxproc -s existing.xsl new.slax

To run a script::

    $ slaxproc mine.slax infile.xml outfile.xml

Use the :option:`-g` option to produce good-looking output by enabling
indenting (aka "pretty-printing") of output.  In this example,
since the output filename is not given, the output is written to
the standard output stream (stdout)::

    $ slaxproc -g mine.slax infile.xml

Use the :option:`-p` flag to perform conversion of SLAX and XML
formats for partial data files.  This can be used as a filter inside
an editor to convert a region from one format to the other::

    $ cat in.xml | slaxproc -s -p > out.slax

Use the :option:`-w` option to restrict the output of slaxproc to 1.0
features.

.. _slaxproc-arguments:

Argument Handling
+++++++++++++++++

`slaxproc` accepts the script name, input name, and output name in two ways.
You can say::

    slaxproc script.slax input.xml output.xml

using positional arguments.  This way allows slaxproc to be plug
compatible with xsltproc.

The other way is to give explicit option values using :option:`-n`,
:option:`-i`, and :option:`-o`.  The above command line can be given
as::

   slaxproc -i input.xml -n script.slax -o output.xml

These options can be in any order and can be intermixed with other
arguments.  If none of the values are given, they can still be
parsed positionally.  In this example, the script name is positional
but the input and output file names are positional::

   slaxproc -i input.xml -o output.xml -g -v script.slax

`slaxproc` allows multiple options to be combined in a single argument
and the "--opt=value" and "-ovalue" syntax is supported.

In the following examples, the sets of commands are identical::

  slaxproc -E -g- d --name test-empty-39.slax
  slaxproc -Egd --name=test-empty-39.slax

  slaxproc -F - p -i test-empty-39.slax --width 70
  slaxproc -Fpitest-empty-39.slax --width=70

In addition, the "-a" (--param) option accepts parameters in two ways,
either as distinct arguments or with a "name=value" style.  The
following arguments are equivalent::

    -a name value
    -a name=value
    -aname=value
    --param aname value
    --param aname=value
    --param=aname=value

.. _slaxproc-pound-bang:

"#!" Support
~~~~~~~~~~~~

SLAX supports the "#!" unix scripting mechanism, allowing the first
line of a script to begin with the characters "#" and "!"  followed by
a path to the executable that runs the script and a set of command
line arguments.  For SLAX scripts, this might be something like::

    #!/usr/bin/slaxproc -n

or::

    #!/opt/local/bin/slaxproc -n

or::

    #!/usr/bin/env slaxproc -n

The operating system will add the name of the scripts and any command
line arguments to the command line that follows the "#!".  Adding the
:option:`-n` option (as shown above) allows additional arguments to be
passed in on the command line.  Flexible argument parsing allows
aliases and #! arguments to tailor the slaxproc invocation to match
specific needs.  For example if a script begins with::

    #!/usr/bin/slaxproc -E -n

then additional slaxproc arguments can be given::

    $ that-script -g output.xml

and the resulting command should be::

    /usr/bin/slaxproc -E -n /path/to/that-script -g output.xml

The :option:`-E` option tells slaxproc to use an empty input document,
removing the need for the :option:`-i` option or a positional argument.

If the input or output arguments have the value "-" (or is not
given), the standard input or standard output file will be used.
This allows slaxproc to be used as a traditional unix filter.

Command Line Options
++++++++++++++++++++

Command line options to slaxproc can be divided into two types.  Mode
options control the operation of slaxproc, and are mutually exclusive.
Behavioral options tailor the behavior of slaxproc in minor ways.

.. _slaxproc-modes:

Modes Options
~~~~~~~~~~~~~

.. option:: --check
.. option:: -c

  Perform syntax and content check for a SLAX script, reporting any
  errors detected.  This mode is useful for off-box syntax checks for
  scripts before installing or uploading them.

  ::

     % slaxproc --check ~/trash/test.slax
     script check succeeds

.. option:: --format
.. option:: -F

  Format (aka "pretty print") a SLAX script, correcting indentation and
  spacing to the style preferred by the author (that is, me).

  ::

     % slaxproc --format ugly.slax pretty.slax

.. option:: --json

  Emit JSON output, as if the script used the
  :ref:`output-method json <output-method>` statement.

.. index:: json; json-to-xml
.. option:: --json-to-xml

  Transform JSON input into XML, using the conventions defined in
  :ref:`json-elements`.

  ::

     % echo '{"a": "b"}' | slaxproc --json-to-xml
     <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
     <json>
       <a>b</a>
     </json>

.. option:: --run
.. option:: -r

  Run a SLAX script.  The script name, input file name, and output file
  name can be provided via command line options and/or using positional
  arguments as described in :ref:`slaxproc-arguments`.  Input defaults to
  standard input and output defaults to standard output.  `-r` is the
  default mode for slaxproc.

  The following command lines are equivalent::

     % slaxproc my-script.slax input.xml output.xml
     % slaxproc -r -n my-script.slax -i input.xml -o output.xml

.. option:: --show-select <xpath-expression>

  Show an XPath selection from the input document.  Used to extract
  selections from a script out for external consumption.  This allows
  the consumer to avoid a SLAX parser, but still have visibility into
  the contents of the script.

  The output is returned inside an XML hierarchy with a root element
  named "select".  This makes it possible to return attributes::

     % slaxproc --show-select 'xsl:template/@match' script.slax
     <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
     <select match="@* | * | processing-instruction() | comment()"/>

.. option:: --show-variable <variable-name>

  Show contents of a global variable.  Used to extract static variable
  contents for external consumption.  This allows the consumer of the
  data to avoid a SLAX parser, but still have access to the static
  contents of global variables, such as the $arguments variable.

  The output is returned inside an XML hierarchy with a root element
  named "select"::

     % slaxproc --show-variable '$global' script.slax
     <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
     <select>
       <xsl:variable xmlns:xsl="http://www.w3.org/1999/XSL/Transform"
                     name="global">
         <thing>
           <xsl:value-of select="1"/>
         </thing>
         <thing>
           <xsl:value-of select="2"/>
         </thing>
       </xsl:variable>
     </select>

.. option:: --slax-to-xslt
.. option:: -x

  Convert a SLAX script into XSLT format.  The script name and output file
  name can be provided via command line options and/or using positional
  arguments as described in :ref:`slaxproc-arguments`.

  ::

     % slaxproc --slax-to-xslt my-script.slax your-script.xsl

.. option:: --stream
.. option:: -P

  Run a script through the pin streaming engine, which writes output
  as the input is read rather than after reading the whole document.
  The arguments are those of :option:`--run`, but the input must be a
  file, not standard input::

     % slaxproc --stream my-script.slax input.xml output.xml

.. _xml-to-json:

.. index:: json; xml-to-json
.. option:: --xml-to-json

  Transform XML input into JSON, using the conventions defined in
  :ref:`json-elements`.

  ::

     % echo '<json><a>b</a></json>' | slaxproc --xml-to-json
     { "a": "b" }

.. index:: yaml; xml-to-yaml
.. option:: --xml-to-yaml

  Transform XML input into YAML.

  ::

     % echo '<json><a>b</a></json>' | slaxproc --xml-to-yaml
     ---
     "a": "b"

.. option:: --xpath <xpath-expression>
.. option:: -X <xpath-expression>

  Select data matching an XPath data from input document.  This allows
  slaxproc to operate as a filter.  Note that :option:`--xpath` and
  :option:`--show-select` differ only in the lack of the root element
  on the latter::

     % slaxproc --xpath 'xsl:stylesheet/xsl:template/@match' /tmp/foo.xsl
     <?xml version="1.0"?>
     <results match="@* | * | processing-instruction() | comment()"/>

.. option:: --xslt-to-slax
.. option:: -s

  Convert a XSLT script into SLAX format.  The script name and output file
  name can be provided via command line options and/or using positional
  arguments as described in :ref:`slaxproc-arguments`.

  ::

     % slaxproc --xslt-to-slax your.xsl my.slax


.. _slaxproc-options:

Behavioral Options
~~~~~~~~~~~~~~~~~~

.. option:: --debug
.. option:: -d

  Enable the SLAX/XSLT debugger.  See :ref:`sdb` for complete details
  on the operation of the debugger.

.. option:: --empty
.. option:: -E

  Provide an empty document as the input data set.  This is useful for
  scripts that do not expect or need meaningful input.  The input
  document consists only of a root element ("top")::

    % slaxproc -E -m 'main <top> { copy-of /;} '
    <?xml version="1.0"?>
    <top/>

.. option:: --encoding <name>

  Specifies the text encoding to be used for input documents.  This
  defaults to "UTF-8".

.. option:: --exslt
.. option:: -e

  Enables the EXSLT library, which provides a set of standard extension
  functions.  See exslt.org for more information.

  This option is deprecated; SLAX now finds all extension functions
  automatically and no longer needs specific instructions for the
  EXSLT library.

.. option:: --expression <expr>

  Converts a SLAX expression to an XPATH one, or vice versa, depending
  on the presence of --slax-to-xslt and --xslt-to-slax.

  ::

     % slaxproc -x --expression 'f[name == $one _ "-ext" && mtu]'
     f[name = concat($one, "-ext") and mtu]

.. option:: --help
.. option:: -h

  Displays this help message and exits.  The help message has received
  an unknown number of industry awards from various well-meaning
  organizations.

.. option:: --html
.. option:: -H

  Parse input data using the HTML parser, which differs from XML.  The
  rules are more flexible, but are HTML specific.

.. option:: --ignore-arguments

  Do not process any further arguments.  This can be combined
  with "#!" to allow "distinct" styles of argument parsing.

.. option:: --include <dir>
.. option:: -I <dir>

  Add a directory to the list of directories searched for
  :ref:`include and import <include-import>` files.  The environment
  variable SLAXPATH can be set to a list of search directories,
  separated by colons.

.. index:: pretty-printing
.. option:: --indent
.. option:: -g

  Indent output to make it good looking, aka "pretty-printing".  This
  option is identical to the behavior triggered by the
  ref:`output-method <output-method>`'s `indent` statement::

     output-method {
         indent "true";
     }

.. option:: --indent-width

  Change the number of spaces per indent level from the default
  value of 4.  This affects :option:`--format` mode and indented JSON
  output.  With ``--stream``, it also affects indented XML output,
  which otherwise indents by 3.

.. option:: --input <file>
.. option:: -i <file>

  Use the given file for input.

.. index:: json; json-tagging
.. option:: --json-tagging

  Tag JSON elements in SLAX script input with the 'json' attribute as
  they are parsed into XML.  This allows the :option:`--format` mode
  to transform them back into JSON format.

.. index:: mini-templates; keep-text
.. option:: --keep-text

  When building a script from mini-templates, do not add a template to
  discard normal text.  By default XSLT will display unmatched text
  data, but mini-templates adds a discard action automatically.  The
  `--keep-text` option preserves the original default behavior instead
  of replacing it with the discard action that is typically more
  desirable .

.. option:: --lib <dir>
.. option:: -L <dir>

  Add a directory to the list of directories searched for extension
  libraries.

.. option:: --log <file>

  Write log data to the given file, rather than the default of
  the standard error stream.

.. index:: mini-templates
.. option:: --mini-template <code> or -m <code>

  Allows a simple script to be passed in via the command line using one
  of more `-m` options.  The argument to `-m` is typically a template,
  such as a named or match template, but can be any top-level SLAX
  statement. 

     % slaxproc -E -m 'main <top> { expr date:time(); }'
     <?xml version="1.0"?>
     <top>19:51:11-05:00</top>

.. option:: --name <file>
.. option:: -n <file>

  Use the given file as the SLAX script.

.. index:: json; no-json-types
.. option:: --no-json-types

  Do not generate the "type" attribute in the XML generated by
  `--json-to-xml`.  This type is needed to "round-trip" data back
  into JSON, but is not needed for simple XML output.

.. option:: --no-randomize

  Do not initialize the random number generator.  This is useful if you
  want the script to return identical data for a series of invocation,
  which is typically only used during testing.

.. option:: --no-tty

  Do not use a tty for `sdb` and other tty-related input needs.

.. option:: --output <file>
.. option:: -o <file>

  Write output into the given file.

.. option:: --param <name> <value>
.. option:: --param <name>=<value>
.. option:: -a <name> <value>
.. option:: -a <name>=<value>

  Pass a parameter to the script using the name/value pair provided.
  Note that all values are string parameters, so normal quoting
  rules apply.

.. option:: --partial
.. option:: -p

  Allow the input data to contain a partial SLAX script, with more
  flexible input parsing.  This can be used with the `--slax-to-xslt`
  to perform partial transformations, or with `--format` to format
  sections of SLAX input or to convert XML into SLAX::

    % echo '<top><a>b</a></top>' | slaxproc -s -p
    <top> {
        <a> "b";
    }

.. _profile:

.. option:: --profile <file>

  Enable profiling while the script is executing, writing the profile
  data to the given file.  This accesses the same functionality as the
  :ref:`profile <profiler>` command in the :ref:`debugger <sdb>`.

.. option:: --profile-fixed

  Report every timing value in the profiler output as 42, leaving hit
  counts intact.  The output is then identical from run to run, which
  is only useful for testing.  Used with `--debug` or `--profile`.

.. _profile-mode:

.. option:: --profile-mode <mode>

  Provide additional information to the profiler.  For `brief` mode,
  lines that are not executed are trimmed from the profiler output.
  For `wall` mode, columns for "wall clock" time are added, displaying
  how much time (in seconds) was used for that line.  For
  `callgraph` mode, the per-line report is replaced entirely by a
  gprof-style callgraph report of per-template call relationships.
  Refer to the :ref:`profiler` for additional information.

  When the `--profile-mode` option is used without the `--profile`
  option, profile output is written to the file `profile.output`.

.. option:: --slax-output
.. option:: -S

  Write the output of a script using SLAX-style XML (braces, etc).

.. option:: --trace <file>
.. option:: -t <file>

  Write trace data to the given file.

.. option:: --verbose
.. option:: -v

  Adds very verbose internal debugging output to the trace data output,
  including calls to the slaxLog() function.

.. option:: --version
.. option:: -V

  Show version information and exit.

.. option:: --version-only

  Show only the "version information" line and exit.  This is suitable
  for editors wishing to generate template SLAX scripts for new files.

.. option:: --want-parens

Beginning with version 1.3, SLAX no longer requires parentheses around
the expressions for `if`, `for`, `for-each`, and `while`.  This
follows the highly addictive style of the `Rust` language.  Users more
comfortable with the previous parenthetical style can use this option
to force the use or parens.  This is automatically done with the
`--write-version` option uses a version number less that 1.3.

.. option:: --width <number>

XPath expressions can become quite long and we want `--format` output
to be a pretty as reasonably possible.  The `--width` option allows
the user to specify a particular width for which the formatting will
aim.  Values less that 40 are considered unreasonable and are ignored.

.. option:: --write-version <version>
.. option:: -w <version>

  Write in the given version number on the output file for `-x` or `-s`
  output.  This can be also be used to limit the conversion to avoid
  SLAX 1.1 feature (using `-w 1.0`).

  In this example, the `-w 1.0` option causes `slaxproc` to write the
  `main` statement introduced in SLAX-1.2 in a 1.0 compatible manor::

     % slaxproc --format -m 'main <top> { } ' -w 1.0 --keep-text
     version 1.0;

     match / {
         <top>;
     }

.. index:: sdb
.. index:: debugger
.. _sdb:

The SLAX Debugger (sdb)
-----------------------

The SLAX distribution includes a debugger called `sdb`, which can be
accessed via the `slaxproc` command using the `-d` option.  The
debugger resembles `gdb` command syntax and operation.

::

  (sdb) help
  List of commands:
    append $var += value  Append a value to a variable
    break [loc] [if expr]  Add a breakpoint, optionally conditional (also: when expr)
    callflow [val]  Enable call flow tracing
    condition <num> [expr]  Set, change, or clear a breakpoint's condition
    continue [loc]  Continue running the script
    delete [num]    Delete all (or one) breakpoints
    down [n]        Move the selected frame toward the innermost frame
    finish          Finish the current template
    help            Show this help message
    info            Showing info about the script being debugged
    list [loc]      List contents of the current script
    next            Execute the over instruction, stepping over calls
    over            Execute the current instruction hierarchy
    print <xpath>   Print the value of an XPath expression
    profile [val]   Turn profiler on or off
    reload          Reload the script contents
    run             Restart the script
    set $var = value  Set a variable to a new value
    step            Execute the next instruction, stepping into calls
    tbreak [loc] [if expr]  Add a temporary breakpoint, deleted when hit (also: when expr)
    up [n]          Move the selected frame toward the outermost frame
    where           Show the backtrace of template calls
    quit            Quit debugger

The `info` command can display the following information:

::

  (sdb) info help
  List of commands:
    info breakpoints  Display current breakpoints
    info insert       Display current insertion point
    info locals       Display local variables
    info output       Display output document
    info profile [brief | wall]  Report profiling information

Many of these commands follow their "gdb" counterparts, to the extent
possible.

The location for the `break`, `continue`, and `list` commands can be
either a line number of the current file, a filename and a line
number, separated by a colon, or the name of a template.

::

  (sdb) b 14
  Breakpoint 1 at file ../tests/core/test-empty-21.slax, line 14
  (sdb) b 19
  Breakpoint 2 at file ../tests/core/test-empty-21.slax, line 19
  (sdb) b three
  Breakpoint 3 at file ../tests/core/test-empty-21.slax, line 24
  (sdb) info br
  List of breakpoints:
      #1 template one at ../tests/core/test-empty-21.slax:14
      #2 template two at ../tests/core/test-empty-21.slax:19
      #3 template three at ../tests/core/test-empty-21.slax:24
  (sdb)

A breakpoint can be made conditional by following the location with
`if` (or `when`) and a SLAX expression.  The breakpoint is only hit
when the expression evaluates true; otherwise execution continues
without stopping.  The `condition` command sets, changes, or clears
the condition on a breakpoint that already exists, without needing to
delete and recreate it.  Giving `condition` a breakpoint number with
no expression clears that breakpoint's condition, making it
unconditional again.

::

  (sdb) b loopbody if $x > 3
  Breakpoint 1 at file test.slax, line 13
  (sdb) info br
  List of breakpoints:
      #1 template loopbody at test.slax:13 condition: '$x > 3'
  (sdb) condition 1 $x > 4
  Breakpoint 1 now conditional on '$x > 4'
  (sdb) condition 1
  Breakpoint 1 is now unconditional
  (sdb)

The `tbreak` command adds a breakpoint the same way `break` does, but
the breakpoint is automatically deleted the moment it's hit, so it
only stops execution once, even if its location is reached again
later in the run (for example, inside a loop or a recursive
template).  Like `break`, it accepts an optional `if` (or `when`)
condition; when given, the breakpoint is only hit (and only deleted)
the first time the condition evaluates true, not the first time its
location is merely reached.

::

  (sdb) tbreak loopbody
  Temporary breakpoint 1 at file test.slax, line 13
  (sdb) run
  Reached breakpoint 1, at test.slax:13
  Deleted temporary breakpoint 1
  (sdb) info br
  No breakpoints.
  (sdb) continue

The `up` and `down` commands move the "selected frame" used by
`locals` through the current call stack, without changing where
execution is actually paused.  `up` moves toward the caller (the
outermost frame); `down` moves back toward the frame execution is
actually stopped in (the innermost, or "live", frame).  Each takes
an optional repeat count `n` (default 1), and each prints the newly
selected frame using the same format `where` does, including
`where`'s frame numbering.  Going further than the stack allows
prints a message and leaves the selection where it was, the same way
`gdb` does.  The selection snaps back to the live frame whenever
execution actually advances, via `continue`, `step`, `next`, and
similar commands.

::

  (sdb) where
  #0 template outer() at test.slax:4
  #1 template inner() at test.slax:9
  (sdb) up
  #0 template outer() at test.slax:4
  (sdb) locals
  Local variables:
  var $olabel = [string] "outer"
  (sdb) down
  #1 template inner() at test.slax:9
  (sdb) down
  Bottom (innermost) frame selected; you cannot go down.

Information on the profiler is in the next section (:ref:`profiler`).

The `info insert` and `info output` commands allow visibility into the
current output document being generated by libxslt.  `insert` shows
the current insertion point, typically as an XML hierarchy, where the
next element inserted will appear at the end of that hierarchy.
`output` displays the current state of the entire output document.

The `info locals` command displays the current set of local variables
and their values.

The `set` and `append` commands let you change the value of a
variable while stopped in the debugger, with the current document and
evaluation context fully available to the new value. `value` can be a
scalar, a quoted string, a general XPath expression (including one
that references other live variables or walks the current document),
or a SLAX node constructor or block:

::

  (sdb) set $top = "hello"
  $top =
  [string] "hello"
  (sdb) set $top = <one> "this";
  $top =
  [rtf] (1)
  <one>this</one>

  (sdb) set $top = { <one> 11; <two> 22; <three> 33; }
  $top =
  [rtf] (1)
  <one>11</one>
  <two>22</two>
  <three>33</three>

  (sdb) set $top = .
  $top =
  [node-set] (1)

Only a variable that already exists can be set or appended to --
`set`/`append` never create a new variable. Assigning to an unknown
name, or using either command without a value, is reported as an
error:

::

  (sdb) set $nosuch = 1
  variable not found: $nosuch
  (sdb) set $top =
  missing value for variable '$top'

This works on any kind of variable, not just one declared `mvar` --
plain `var` and `param` targets are settable too. The one divergence
from the in-script `set` statement: a `{ ... }`-assigned value takes
on plain `var` semantics (a result tree fragment) regardless of
whether the target was declared `mvar`, rather than being flattened
into an indexable node-set. As with any XSLT result tree fragment,
applying a further path step or predicate directly to such a value
(`$top[2]`, `$top/*`) raises libxslt's usual "convert it with the
exslt:node-set() function first" error; only a variable already
holding a genuine node-set (for example, one assigned from a path
expression over real document nodes) can be indexed that way.

`append $var += value` adds to the variable's current value instead
of replacing it, with the result depending on the current and new
values' types:

::

  (sdb) set $top = "foo"
  $top =
  [string] "foo"
  (sdb) append $top += "bar"
  $top =
  [string] "foobar"

  (sdb) set $top = "foo"
  $top =
  [string] "foo"
  (sdb) append $top += <two> "22"
  $top =
  [rtf] (1)
  <two>22</two>

  (sdb) set $top = <one> "this";
  $top =
  [rtf] (1)
  <one>this</one>
  (sdb) append $top += "hello"
  $top =
  [rtf] (1)
  <one>this</one>
  <text>hello</text>

  (sdb) append $top += <two> "22"
  $top =
  [rtf] (1)
  <one>this</one>
  <text>hello</text>
  <two>22</two>

A scalar appended to a scalar is concatenated as a string (first
example above). A non-scalar value appended to a scalar discards the
old value outright, becoming the variable's new value (second
example). A scalar value appended to a non-scalar value is wrapped in
a `<text>` element and added as a new child (third example). A
non-scalar value appended to a non-scalar value has every node in the
new value merged into the variable's existing content (fourth
example).

A constructed node can use any namespace prefix already declared in
the script being debugged, not just the default or `xsl` namespace:

::

  (sdb) append $top += <my:tag> "nsval"
  $top =
  [rtf] (1)
  <one>this</one>
  <text>hello</text>
  <two>22</two>
  <my:tag xmlns:my="http://example.com/my">nsval</my:tag>

.. index:: profiler
.. _profiler:

The SLAX Profiler
-----------------

The SLAX debugger includes a profiler which can report information
about the activity and performance of a script.  The profiler is
automatically enabled when the debugger is started, and tracks script
execution until the script terminates.  At any point, profiling
information can be displayed or cleared, and the profiler can be
temporarily disabled or enabled.

Use the `profile` command to access the profiler::

  (sdb) help profile
  List of commands:
    profile callgraph <file>  Enable callgraph profiling, writing output to <file>
    profile flamegraph <file>  Enable flame-graph profiling, writing output to <file>
    profile clear   Clear  profiling information
    profile off     Disable profiling
    profile on      Enable profiling
    profile report [brief | wall | callgraph | flamegraph] [<file>]  Report profiling information
  (sdb)

The profile report includes the following information:

- Line -- line number of the source file
- Hits -- number of times this line was executed
- User -- the number of microseconds if "user" time spent processing this line
- U/Hit -- average number of microseconds per hit
- System -- the number of microseconds if "system" time spent
  processing this line
- S/Hit -- average number of microseconds per hit
- Source -- Source code line

The `brief` option instructs sdb to avoid showing lines that were not
hit, since there is no valid information for them.  Without the
`brief` option, dashes are displayed.

In the following example, the source code data is heavily truncated
(with "....")  to allow the material to fit on this page.  sdb would
not truncate these lines::

  (sdb) run
  <?xml version="1.0"?>
  <message>Down rev PIC in Fruvenator, Fru-Master 3000</message>
  Script exited normally.
  (sdb) profile report
   Line   Hits   User    U/Hit  System    S/Hit Source
      1      -      -        -       -        - version 1.0;
      2      -      -        -       -        -
      3      2      4     2.00       8     4.00 match / {
      4      1     25    25.00      13    13.00     var ....
      5      -      -        -       -        -
      6      -      -        -       -        -     for-each....
      7      1     45    45.00      10    10.00          ..
      8      1     12    12.00       5     5.00         <message>
      9      1     45    45.00      15    15.00          ....
     10      -      -        -       -        -     }
     11      -      -        -       -        - }
  Total      6    131               51   Total
  (sdb) pro rep b
   Line   Hits   User    U/Hit  System    S/Hit Source
      3      2      4     2.00       8     4.00 match / {
      4      1     25    25.00      13    13.00     var  ....
      7      1     45    45.00      10    10.00          ....
      8      1     12    12.00       5     5.00      <message>
      9      1     45    45.00      15    15.00          ....
  Total      6    131               51   Total
  (sdb)

This information not only shows how much time is spent during code
execution, but also shows which lines are being executed, which
can help debug scripts where the execution does not match
expectations.

The `wall` option reports "wall clock" time, covering actions that
consume time that aren't accounted for in the system and user time
numbers, including retrieving a document using a `curl:single()` call
or performing a NETCONF RPC.  Knowing the actual number of seconds
spent per line can give valuable profiling information.  The 'Wall
Clock' total and percentage columns are added to the profiler output,
showing the time in seconds that was spent executing that line and the
percentage of the total time this represents.

The profiling is not "Monte Carlo", or clock based, but is based on
trace data generated as each SLAX instruction is executed, giving
more accurate and precise data.

.. index:: callgraph
.. _callgraph:

**Callgraph profiling**

The profiler also supports a `callgraph` report, which shows
per-template call relationships in the style of Unix `gprof`, rather
than the per-line timing shown above.  This reuses libxslt's own
template-level profiler rather than sdb's line-level one, so it is
driven by a different pair of commands: `profile callgraph <file>`
enables it (in place of plain `profile on`), and writes the report to
`<file>` once the script finishes running; `profile report callgraph`
then prints that file's contents.  `report` also takes an optional
`<file>` of its own; when given, the report is written there instead,
otherwise it falls back to the armed file, or the console if nothing
was armed.

::

  (sdb) profile callgraph out/profile-callgraph.prof
  Enabling callgraph profiling, output to out/profile-callgraph.prof
  (sdb) run
  <?xml version="1.0"?>
  <out><a/><b/><a/><done-b/></out>
  Script exited normally.
  (sdb) profile report callgraph
  number               match                name      mode  Calls Tot 100us Avg

      0                                        a                2      1      0
      1                                        b                2      1      0
      2                    /                                    1      0      0

                           Total                                5      2

  index % time    self  children    called     name
                  0.000    0.000      1/2         / [2]
                  0.000    0.000      1/2         b [1]
  [0]    50.00    0.000    0.000      2     a [0]
                  0.000    0.000      2/2         b [1]
  -----------------------------------------------
                  0.000    0.000      2/2         a [0]
  [1]    50.00    0.000    0.000      2     b [1]
                  0.000    0.000      1/1         a [0]
  -----------------------------------------------
                  0.000    0.000      1/1         - [3]
  [2]     0.00    0.000    0.000      1     / [2]
                  0.000    0.000      1/1         a [0]
  -----------------------------------------------

  Index by function name
  [0] a (../tests/sdb/profile-callgraph.slax:9)
  [1] b (../tests/sdb/profile-callgraph.slax:18)
  [2] / (../tests/sdb/profile-callgraph.slax:3)

  (sdb)

Each template is assigned an index number (`[0]`, `[1]`, ...), listed
at the end in the "Index by function name" table along with the file
and line where it is defined.  The report is organized into one block
per template (set off by dashed lines), each with:

- The template's own line, giving its index, the percentage of total
  time attributed to it (its own time plus the time of everything it
  calls), its own time, time spent in its children, how many times it
  was called, and its name.
- One line above that for each caller, showing how much time that
  caller is charged for calls into this template, and what fraction of
  this template's total calls came from that caller (`x/y`).
- One line below that for each template this one calls, in the same
  `x/y` form, from the callee's point of view.

A caller shown as `-` (as seen for `/` above) stands for calls that
cannot be attributed to any specific caller template -- here, the
implicit call libxslt makes to apply the stylesheet's root match (`/`)
in the first place.

Because the row order and `[N]` indices in this report are assigned
by sorting on measured execution time, they are not guaranteed to be
stable from run to run, especially for a script fast enough that
timing is dominated by measurement noise.  Only the call counts and
the callgraph structure itself (which templates call which, and how
many times) are guaranteed to reproduce.

.. index:: flamegraph
.. _flamegraph:

**Flame-graph profiling**

The profiler also supports a `flamegraph` report, which records, for
every distinct call path through the script's templates, how much
time was spent with that exact path on the call stack.  This is
sdb's own call-path profiler (unlike the `callgraph` report above,
which reuses libxslt's gprof-style profiler), and is driven by a
matching pair of commands: `profile flamegraph <file>` enables it
(in place of plain `profile on`), and writes the report to `<file>`
once the script finishes running; `profile report flamegraph` then
prints that file's contents.  As with `callgraph`, `report` also
takes an optional `<file>` of its own; when given, the report is
written there instead, otherwise it falls back to the armed file, or
the console if nothing was armed.

::

  (sdb) profile flamegraph out/profile-flamegraph.prof
  Enabling flame-graph profiling, output to out/profile-flamegraph.prof
  (sdb) run
  <?xml version="1.0"?>
  <out><a/><b/><a/><b/><a/><done-b/></out>
  Script exited normally.
  (sdb) profile report flamegraph
  Wrote 13 lines of data to file 'out/profile-flamegraph.prof'
  (sdb) quit

The output file holds one line per distinct call path, in the
"folded stack" format used by Brendan Gregg's `FlameGraph` tools: the
path itself, as a semicolon-separated list of frames from the root
down, followed by a space and the number of microseconds of self
time measured with that path on the stack::

  match / 9
  match /;template a 5
  match /;template a;[global] 3
  match /;template a;[global];template b 2
  match /;template a;[global];template b;[global] 4

Each `;`-separated segment is one stack frame -- either `match
<pattern>` for the template that `xsl:apply-templates` selected by
matching a node, or `[global]` for the implicit frame used while
evaluating top-level expressions between template calls.  Rows are
sorted alphabetically by path, so, unlike `callgraph`, this report is
already stable from run to run; only the trailing microsecond counts
vary.

To turn the saved file into the familiar flame-graph SVG, fetch
`flamegraph.pl` from the FlameGraph project
(https://github.com/brendangregg/FlameGraph) and run it directly on
the file -- no conversion step is needed, since sdb already writes
the folded-stack format `flamegraph.pl` expects::

  git clone https://github.com/brendangregg/FlameGraph
  FlameGraph/flamegraph.pl out/profile-flamegraph.prof > profile-flamegraph.svg

Open the resulting `.svg` in a browser for an interactive flame
graph: each box is a stack frame, its width proportional to the self
time measured for that path, and clicking a box zooms into that
subtree.

The profiler can also be accessed using the :ref:`slaxproc <slaxproc>`
:ref:`--profile <profile>` option.  The `brief` and `wall` modes, and
the callgraph and flame-graph reports described above, can all be
selected with the :ref:`--profile-mode <profile-mode>` option
(`brief`, `wall`, `callgraph`, or `flamegraph`).

.. index

callflow
--------

The `callflow` command enables the printing of informational data when
levels of the script are entered and exited.  The lines are simple,
but reference the instruction, filename, and line number of the
frame::

  callflow: 0: enter <xsl:template> in match / at empty-15.slax:5
  callflow: 1: enter <xsl:variable> at empty-15.slax:13
  callflow: 1: exit <xsl:variable> at empty-15.slax:13
  callflow: 1: enter <xsl:variable> at empty-15.slax:20
  callflow: 1: exit <xsl:variable> at empty-15.slax:20
  callflow: 0: exit <xsl:template> in match / at empty-15.slax:5
