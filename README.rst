=======
libslax
=======

.. image:: https://shields.io
   :target: https://github.com
   :alt: GitHub Release

.. image:: https://readthedocs.org
   :target: https://readthedocs.io
   :alt: Documentation Status

.. image:: https://shields.io
   :target: https://github.com
   :alt: BSD-3-Clause License

.. image:: https://shields.io
   :target: https://github.com
   :alt: GitHub Issues

**A clean, C- and Perl-inspired syntax for XSLT—giving you the full power of XML transformation without the XML tag soup.**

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
  Perl-like blocks (``if``, ``else if ``, ``else``, ``for-each``,
  ``var``, ``while``).  Braces are used for nesting, providing a
  familiar syntax, and simple concepts like XPath expressions are
  natively handled, without annoying escaping.  Iterator variables can
  be used in the ``for $this in $list { ... }`` statements.  Even the
  new ``main`` statement helps SLAX script feel more natural.

* **Familiar operators:** SLAX allows the use of normal programming
  operators like "&&", "||", and "==", and adds "!x" and "?:"
  operators, leveraging your "finger memory".  Template invocations
  mimic traditional function calls.

* **100% XSLT Compatible:** SLAX is a direct alternative syntax for
  XSLT. SLAX scripts translate cleanly into standard XSLT, and
  existing XSLT stylesheets can be converted seemlessly into SLAX.

* **Zero Runtime Lock-In:** Use ``slaxproc`` to pre-compile your
  ``.slax`` scripts into standard ``.xsl`` files for deployment
  anywhere an XSLT 1.0 processor runs — or execute them directly via
  ``libslax``.

* **Built-In Tooling & Debugging:** Unlike raw XSLT workflows,
  ``libslax`` ships with a complete developer toolkit, including an
  interactive debugger (``sdb``), with a profiler, callflow analysis,
  and flamegraph support.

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

**Traditional XSLT:**

.. code-block:: xml

   <xsl:template match="interface">
     <xsl:if test="status = 'up'">
       <active-interface name="{name}">
         <xsl:value-of select="ip-address"/>
       </active-interface>
     </xsl:if>
   </xsl:template>

**The Same Logic in SLAX:**

.. code-block::

   match interface {
       if (status == "up") {
           <active-interface name=name> ip-address;
       }
   }

What's Included in ``libslax``
==============================

When you build and install ``libslax``, you get both the C library and
a suite of command-line tools:

* **libslax Library:** Embeddable C library built on ``libbxml``
  (derived from ``libxml2``) and ``libbxslt`` (derived from
  ``libxslt``) for parsing, converting, and executing SLAX scripts.
  (New library names avoid conflicting with other installed versions.)

* **slaxproc (The SLAX Processor):** Run SLAX scripts directly
  against XML documents, or convert seamlessly between ``.slax`` and
  ``.xsl`` formats.  Format full or partial program text.  Convert
  between XML and slax-style content (braces).

* **sdb (The SLAX Debugger):** Step through templates, set breakpoints
  (including conditional ones), inspect variables, watch for changing
  variables, evaluate XPath expressions interactively, and print
  backtraces, local variables and more.

* **slaxprof (The SLAX Profiler):** Identify bottlenecks and
  measure execution time across templates in complex transformations.

* **callflow and flamegraphs:** Visualize template execution paths and
  call hierarchies.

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

    version 1.2;            /* All scripts start with "version" */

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

.. code-block::

    <?xml version="1.0" encoding="UTF-8" standalone="yes"?>
    <xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
      <!-- All scripts start with "version" -->
      <xsl:param name="name" select="&quot;Poe&quot;"/>
      <!-- Script parameters with default values -->
      <xsl:variable name="favorites-temp-1">
        <!-- ":=" avoids RTFs -->
        <name hidden="yes">Spillane</name>
        <name>Doyle</name>
        <!-- Creates elements and attributes -->
        <name>Poe</name>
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

   git clone https://github.com
   cd libslax
   sh ./bin/setup.sh
   ./configure
   make
   sudo make install

* (See the `Building libslax documentation <https://readthedocs.io>`_ or platform-specific notes on Linux, macOS, and FreeBSD.)*

Running Your First Script
-------------------------

1. Create a file named ``hello.slax``:

   .. code-block:: 

      version 1.2;

      match / {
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
