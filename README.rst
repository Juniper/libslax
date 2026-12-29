=======
libslax
=======

[ Releases_ ] [ Documentation_ ][ Issues_ ]

.. _Releases: https://github.com/Juniper/libslax/releases
.. _Documentation: https://libxo.readthedocs.io/en/latest
.. _Issues: https://github.com/Juniper/libslax/issues


**A clean, C- and Perl-inspired syntax for XSLT—giving you the full
power of XML transformation without the XML tag soup.**

``libslax`` is an open-source implementation of **SLAX** (Stylesheet
Language Alternative syntaX), developed by Juniper Networks. Built
directly on top of ``libxml2`` and ``libxslt``, SLAX compiles 1:1 into
standard XSLT while letting you write readable, maintainable scripts
using familiar curly braces, variables, and control structures.

.. contents:: Table of Contents
   :depth: 2
   :local:

Why SLAX?
=========

XSLT is a powerful functional language for transforming XML, but its
verbose XML-based syntax makes even simple logic painful to read,
write, and maintain. **SLAX solves the syntax problem without
sacrificing XSLT's power.**

* **Human-Readable Syntax:** Replace deeply nested ``<xsl:if>``,
  ``<xsl:choose>``, and ``<xsl:variable>`` tags with clean, C- and
  Perl-like blocks (``if``, ``else if``, ``else``, ``for-each``,
  ``var``, ``while``).  Braces are used for nesting, providing a
  familiar syntax, and simple concepts like XPath expressions are
  natively handled, without annoying escaping.  Iterator variables can
  be used in the ``for $this in $list { ... }`` statements::

    if $depth < 10 {
        <shallow> "definitely";
    } else if $depth < 20 {
        <deeper> "sort of";
    } else {
        <deep> "very";
    }

* **Simple Content Creation:** Make XML content using tags, braces,
  and semicolons::

   <top> {
       <more> {
           <name> $variable-reference;
           <size> some/xpath/reference/size;
           if $need-lots {
               <lots> $some + $more - $that;
           }
       }
   }

* **Simple XPath usage:** XPaths is a powerful expression syntax for
  finding content, and most transformations have a simple pattern:
  (a) find some XML, (b) do something with it.  SLAX is ideal for
  this::

    /*
     * Select <song> elements with a certain criteria: find every song
     * with a duration under 15 minutes on an album whose title is
     * less than 6 characters long from a group whose name starts with "a".
     */ 
    for-each group[starts-with(name, "a")]/album[length(title) < 6]/song[duration > 15 * 60] {
        <song> {
            <group> ../../name;  /* group is the grandparent */
            <album> ../title;    /* album is the parent */
            <song> name;         /* song is the current node */
        }
    }

* **main Statement:** The ``main`` statement 

  The new ``main`` statement helps SLAX script feel more natural.  It
  specifies the start of the script, and allows an optional top-level
  element::

    main {
        <hello>;
    }

  Or::

    main <data> {
        <sample> "value";
    }

* **Familiar Operators:** SLAX allows the use of normal programming
  operators like "&&", "||", and "==".  This leverages your "finger
  memory" and avoid teaching bad behaviors (e.g. testing using "=")::

    if $matched && ($liked || $title == "Angel") {
        <yup>;
    }

* **New Operators:** SLAX adds "!x" for negation, as well as the "?:"
  operator, in both ``$cond : $if-true : $if-false`` and ``$value ?:
  $default-value``.  The concat operator ("_") allows ``var $full =
  name/first _ " " _ name/last;``::

    var $user = this/user ?: that/user ?: other/user ?: "unknown " _ $type;

* **RTF Avoidance:** RTFs (Result Fragment Trees) are an unfortunate
  feature of XSLT, preventing the direct manipulation of data until it
  has been converted to a node-set. SLAX scripts can use the ":="
  operator to automatically convert an RTF to a node-set::

    var $codes := {     /* ":=" turns the data into a node-set */
        <map name="fish" code=15>;
        <map name="deer" code=24>;
        <map name="bear" code=12>;
        <map name="duck" code=4>;
        <map name="lion" code=77>;
    }

    param $animal = "duck"; /* Command line parameter */

    /* Find the matching code using a mapping lookup */
    var $code = $codes/map[@name == $animal]/@code;

* **Templates and Arguments:** Template invocations mimic traditional
  function calls, but with named parameters (``call emit($max =
  5);``).  Parameters are pass-by-name, not position, with the value
  defaulting to an in-scope variable of the same name.  If you have
  ``$depth`` in scope, you say ``call tname($count = $count + 1,
  $depth);`` and $depth is passed with the in-scope variable value::

    template emit ($count = 0, $max = 10) {
        if $count <= $max {
            <line count=$count>; /* Emit the line with a count attribute */

            /* Recurse: increment $count but pass the current $max */
            call emit($max, $count = $count + 1); /* Order doesn't matter */
        }
    }

* **100% XSLT Compatible:** SLAX is a direct alternative syntax for
  XSLT. SLAX scripts translate cleanly into standard XSLT, and
  existing XSLT stylesheets can be converted seamlessly into SLAX.

* **Zero Runtime Lock-In:** Use ``slaxproc`` to pre-compile your
  ``.slax`` scripts into standard ``.xsl`` files for deployment
  anywhere an XSLT 1.0 processor runs — or execute them directly via
  ``libslax``.  (Many SLAX features use extension functions, which
  would need to be available in your run-time environment.)

* **Optional Mutable Variables:** Use ``mvar`` to declare mutable
  variables, which can be changed or modified.  Use the ``while``
  statement when making loops using ``mvar``::

    mvar $this = <this> "one";
    set $this = <that> "one";
    append $this += <another> "one";   /* Append to existing value */

* **Built-In Tooling & Debugging:** ``libslax`` ships with a complete
  developer toolkit, including an interactive debugger (``sdb``), with
  a profiler, callflow analysis, and flamegraph support.

* **Batteries-Included Extensions:** Go beyond standard XSLT with
  built-in extension libraries for networking (``curl``), databases
  (``db``), operating system calls (``os``), bitwise operations
  (``bit``), cryptography (``crypto``), and a rich set of
  indispensable functions in the ``slax`` library, including
  additional string operations, regular expressions, input prompting,
  and other essentials.

* **Automatic namespaces:** ``libslax`` can determine the namespace
  behind a "standard" prefix automatically using a simple installation
  pattern, simplifying scripts.

If you (like me) like the niche that XSLT fills but dislike the way it
fills it, **SLAX** is for you.

SLAX vs. XSLT at a Glance
=========================

Compare how a simple conditional loop looks in traditional XSLT versus
SLAX:

**Example Code in SLAX:**

.. code-block::

    version 1.3;
    
    main <data> {
        apply-templates deep/data/interfaces;
    }
    
    match interface {
        var $label = name _ " (" _ description _ ")";
        var $tier = {
            if status == "up" && speed >= 10000 {
                expr "high-speed";
            
            } else if status == "up" {
                expr "standard";
            
            } else {
                expr "offline";
            }
        }
        
        call emit-port($port = name, $label, $tier);
    }
    
    template emit-port ($port, $label, $tier = "unknown") {
        <port name=$port tier=$tier> $label;
    }

**The Same Logic in Traditional XSLT:**

.. code-block:: xml

    <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
    <xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
      <xsl:template match="/">
        <data>
          <xsl:apply-templates select="deep/data/interfaces"/>
        </data>
      </xsl:template>
      <xsl:template match="interface">
        <xsl:variable name="label" select="concat(name, &quot; (&quot;, description, &quot;)&quot;)"/>
        <xsl:variable name="tier">
          <xsl:choose>
            <xsl:when test="status = &quot;up&quot; and speed &gt;= 10000">
              <xsl:text>high-speed</xsl:text>
            </xsl:when>
            <xsl:when test="status = &quot;up&quot;">
              <xsl:text>standard</xsl:text>
            </xsl:when>
            <xsl:otherwise>
              <xsl:text>offline</xsl:text>
            </xsl:otherwise>
          </xsl:choose>
        </xsl:variable>
        <xsl:call-template name="emit-port">
          <xsl:with-param name="port" select="name"/>
          <xsl:with-param name="label" select="$label"/>
          <xsl:with-param name="tier" select="$tier"/>
        </xsl:call-template>
      </xsl:template>
      <xsl:template name="emit-port">
        <xsl:param name="port"/>
        <xsl:param name="label"/>
        <xsl:param name="tier" select="&quot;unknown&quot;"/>
        <port name="{$port}" tier="{$tier}">
          <xsl:value-of select="$label"/>
        </port>
      </xsl:template>
    </xsl:stylesheet>

What's Included in ``libslax``
==============================

When you build and install ``libslax``, you get both the C library and
a suite of command-line tools:

* **libslax Library:** Embeddable C library built on ``libbxml``
  (derived from ``libxml2``) and ``libbxslt`` (derived from
  ``libxslt``) for parsing, converting, and executing SLAX scripts.
  (New library names avoid conflicting with other installed versions.)

* **The SLAX Processor (slaxproc):** Run SLAX scripts directly against
  XML documents, or convert seamlessly between ``.slax`` and ``.xsl``
  formats.  Format full or partial program text.  Convert between XML
  and slax-style content (braces).

* **The SLAX Debugger (sdb):** Step through templates, set breakpoints
  (including conditional ones), inspect variables, watch for changing
  variables, evaluate XPath expressions interactively, and print
  backtraces, local variables and more.

* **The SLAX Profiler:** Identify bottlenecks and measure execution
  time across templates in complex transformations.

* **callflow and flamegraphs:** Visualize template execution paths and
  call hierarchies.

* **The YANG Compiler (yangc):** Compile YANG or YIN modules into a
  schema database, then validate XML data against it and apply
  edit-config requests.  See ``doc/yangc.rst``.

Extension Libraries
-------------------

``libslax`` extends XSLT with practical modules for real-world
automation and systems scripting:

* ``bit`` — Bitwise manipulation functions
* ``curl`` — HTTP/HTTPS requests and network transfers
* ``db`` — SQLite and database integration
* ``os`` — Filesystem and operating system utilities
* ``slax`` - a cornucopia of indispensable functions
* ``xutil`` — XML utility and helper functions
* ``crypto`` — Cryptographic hashing and encoding (via EXSLT and ``libgcrypt``)

Another Example
===============

Another example that inspects an input catalog of authors for a set of
favorites:

.. code-block::

    version 1.3;            /* All scripts start with "version" */

    param $name = "Poe";    /* Script parameters with default values */

    var $favorites := {     /* ":=" avoids RTFs */
        <name> "Doyle";     /* Creates elements and attributes */
        <name> "Poe";
        <name hidden="yes"> "Spillane";
    }

    main <out> {               /* A match template */
        /* Parameters are passed by name to templates */
        call test($elt = "author", $name);
    }

    /* Default parameter values are set in the template signature */
    template test ($name, $elt = "default") {
        for $this in $favorites/name {
            if $name == $this && !$this/@hidden {
                element $elt {
                    copy-of .//author[name/last == $this];
                }
            } else if $name == $this {
                message "Hidden: " _ $name;
            }
        }
    }

The Same Code in XSLT:

.. code-block::

    <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
    <xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
      <!-- All scripts start with "version" -->
      <xsl:param name="name" select="&quot;Poe&quot;"/>
      <!-- Script parameters with default values -->
      <xsl:variable name="favorites-temp-1">
        <!-- ":=" avoids RTFs -->
        <name>Doyle</name>
        <!-- Creates elements and attributes -->
        <name>Poe</name>
        <name hidden="yes">Spillane</name>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="favorites" select="slax-ext:node-set($favorites-temp-1)"/>
      <xsl:template match="/">
        <out>
          <!-- A match template -->
          <!-- Parameters are passed by name to templates -->
          <xsl:call-template name="test">
            <xsl:with-param name="elt" select="&quot;author&quot;"/>
            <xsl:with-param name="name" select="$name"/>
          </xsl:call-template>
        </out>
      </xsl:template>
      <!-- Default parameter values are set in the template signature -->
      <xsl:template name="test">
        <xsl:param name="name"/>
        <xsl:param name="elt" select="&quot;default&quot;"/>
        <xsl:variable name="slax-dot-1" select="."/>
        <xsl:for-each select="$favorites/name">
          <xsl:variable name="this" select="."/>
          <xsl:for-each select="$slax-dot-1">
            <xsl:choose>
              <xsl:when test="$name = $this and not($this/@hidden)">
                <xsl:element name="{$elt}">
                  <xsl:copy-of select=".//author[name/last = $this]"/>
                </xsl:element>
              </xsl:when>
              <xsl:when test="$name = $this">
                <xsl:message>
                  <xsl:value-of select="concat(&quot;Hidden: &quot;, $name)"/>
                </xsl:message>
              </xsl:when>
            </xsl:choose>
          </xsl:for-each>
        </xsl:for-each>
      </xsl:template>
    </xsl:stylesheet>


Quick Start
===========

Prerequisites
-------------

Ensure you have the following dependencies installed before building from source:

* ``libxml2`` (development headers)
* ``libxslt`` (development headers)
* ``libcurl`` (optional, for the ``curl`` extension)
* ``libsqlite3`` (optional, for the ``db`` extension)
* Standard C build toolchain (``autoconf``, ``automake``, ``libtool``, ``bison``)

Building from Source
--------------------

.. code-block:: bash

   git clone https://github.com/Juniper/libslax
   cd libslax
   sh ./bin/setup.sh
   ./configure
   make
   sudo make install

(See the `Building libslax documentation <https://readthedocs.io>`_ or
platform-specific notes on Linux, macOS, and FreeBSD.)*

Running Your First Script
-------------------------

1. Create a file named ``hello.slax``:

   .. code-block:: 

      version 1.3;

      main {
          <greeting> "Hello from SLAX!";
      }

2. Execute it with ``slaxproc``:

   .. code-block:: bash

      slaxproc --pretty hello.slax input.xml

3. Or convert it to standard XSLT:

   .. code-block:: bash

      slaxproc --slax-to-xslt hello.slax hello.xsl

Documentation & Resources
=========================

* **Full Language & API Documentation:** `libslax.readthedocs.io
  <https://readthedocs.io>`_

* **Releases & Source Code:** `Juniper/libslax on GitHub
  <https://github.com/Juniper/libslax>`_

* **Project Wiki:** `libslax GitHub Wiki
  <https://github.com/Juniper/libslax/wiki>`_

License
=======

``libslax`` is licensed under the **BSD 3-Clause License**. See the
`LICENSE <https://github.com>`_ file for details.

Acknowledgments
===============

``libslax`` builds upon the foundational work of Daniel Veillard and
contributors to the ``libxml2`` and ``libxslt`` projects.
