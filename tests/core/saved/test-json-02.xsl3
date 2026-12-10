<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:xutil="http://xml.libslax.org/xutil" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="xutil slax-ext slax">
  <xsl:template match="/">
    <op-script-results>
      <xsl:variable name="xml-temp-1">
        <json>
          <color>red</color>
        </json>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="xml" select="slax-ext:no-rtf($xml-temp-1)"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="str" select="slax-ext:no-rtf(xutil:xml-to-json($xml))"/>
      <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:output($str)"/>
    </op-script-results>
  </xsl:template>
</xsl:stylesheet>
