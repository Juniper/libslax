<!---
# $Id$
#
# Copyright 2013, Juniper Networks, Inc.
# All rights reserved.
# This SOFTWARE is licensed under the LICENSE provided in the
# ../Copyright file. By downloading, installing, copying, or otherwise
# using the SOFTWARE, you agree to be bound by the terms of that
# LICENSE.
#-->

## libslax

Welcome to libslax, an implementation of the SLAX language, an
alternate syntax for XSLT that follow the patterns of C and Perl.
This library builds on the most excellent work of Daniel Veillard et
al in the [libxml2 and libxslt libraries](http://xmlsoft.org), for
which I heartily give thanks.

SLAX is an alternative syntax for XSLT, a language encoded in XML,
which is an excellent machine-to-machine interface, but is not
designed for human consumption.  Instead a more familiar syntax is
used, echoing C, Rust, and other languages.

# Example from doc/examples.rst
```
    version 1.2;            /* All scripts start with "version" */

    param $name = "Poe";    /* Script parameters with default values */

    var $favorites := {     /* ":=" avoids RTFs */
        <name hidden="yes"> "Spillane";
        <name> "Doyle";     /* Creates elements and attributes */
        <name> "Poe";
    }

    main <out> {               /* A match template */
        /* Parameters are passed by name to templates */
        call test($elt = "author", $name);
    }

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
```

SLAX add many features to XSLT, including:
- using curly braces for scoping
- statements as first-class constructs (if/else if/else, for/for-each)
- familiar operators: "&&", "||", "==", "!x", "?:"
- mutable variables
- template invocation mimics functions call syntax
- simplified content creation
- JSON integration
- ability to convert scripts to/from XSLT
- automatic namespace definitions
- iteration variables: for $this in $list { ... }
- built-in extension library
- loadable extension libraries (access to curl, os, databases, etc)
- interactive debugger (sdb)
- execution profiler featuring callflows and flamegraphs

Compare this slax script and the equivalent XSLT:

```slax
version 1.2;

match interfaces {
    <active-interfaces> {
        for-each (interface) {
            if (admin-status == "up" && oper-status == "up") {
                <name> name;
            } else {
                <down-interface> name;
            }
        }
    }
}
```

```xslt
<xsl:stylesheet version="1.0" xmlns:xsl="http://w3.org">
  <xsl:template match="interfaces">
    <active-interfaces>
      <xsl:for-each select="interface">
        <xsl:choose>
          <xsl:when test="admin-status = 'up' and oper-status = 'up'">
            <name><xsl:value-of select="name"/></name>
          </xsl:when>
          <xsl:otherwise>
            <down-interface><xsl:value-of select="name"/></down-interface>
          </xsl:otherwise>
        </xsl:choose>
      </xsl:for-each>
    </active-interfaces>
  </xsl:template>
</xsl:stylesheet>
```

Check our
[github release page](https://github.com/Juniper/libslax/releases)
to find the latest release.

Please visit the 
[libslax documentation](https://libslax.readthedocs.io/en/latest/)
for more information, documentation, examples, and notes on
SLAX and libslax.
