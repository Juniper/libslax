<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:xutil="http://xml.libslax.org/xutil" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="xutil slax">
  <!-- A long single-line JSON value: 300 members of two-character
values, so that one write ends exactly at the end of the writer's
buffer.  Expected: <length>4093</length> (4092 characters and the
newline), and <json> holding '{ "k0": "xx", "k1": "xx", ...
"k299": "xx" }', with no member missing. -->
  <xsl:template match="/">
    <xsl:variable name="w">
      <w>
        <xsl:variable name="slax-dot-1" select="."/>
        <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(0, 299)">
          <xsl:variable name="i" select="."/>
          <xsl:for-each select="$slax-dot-1">
            <element name="{concat(&quot;k&quot;, $i)}">xx</element>
          </xsl:for-each>
        </xsl:for-each>
      </w>
    </xsl:variable>
    <top>
      <xsl:variable name="json" select="xutil:xml-to-json($w/w)"/>
      <length>
        <xsl:value-of select="string-length($json)"/>
      </length>
      <json>
        <xsl:value-of select="$json"/>
      </json>
    </top>
  </xsl:template>
</xsl:stylesheet>
