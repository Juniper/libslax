<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="slax">
  <!-- A value typed only via xsltValueOf (not JSON construction) must
serialize as a bare JSON number/boolean under output-method json,
the same way it does through xutil:xml-to-json(). -->
  <xsl:output xmlns:slax="http://xml.libslax.org/slax" method="xml" slax:make="json"/>
  <xsl:template match="/">
    <top>
      <xsl:variable name="n" select="4 + 5"/>
      <num>
        <xsl:value-of select="$n"/>
      </num>
      <flag>
        <xsl:value-of select="true()"/>
      </flag>
      <label>
        <xsl:text>hello</xsl:text>
      </label>
    </top>
  </xsl:template>
</xsl:stylesheet>
