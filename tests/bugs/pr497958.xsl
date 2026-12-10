<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="x" select="slax-ext:no-rtf(concat(div, ./*, mod))"/>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="y" select="slax-ext:no-rtf(div div div + mod mod mod)"/>
  <xsl:template match="/">
    <output>
      <xsl:value-of select="concat(&quot;Here is the data: &quot;, ./*[1])"/>
    </output>
    <output>thisandthat</output>
  </xsl:template>
</xsl:stylesheet>
