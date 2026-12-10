<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:template match="/">
    <op-script-results>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="how" select="slax-ext:no-rtf(substring(&quot;and&quot;, 1))"/>
      <xsl:call-template name="test">
        <xsl:with-param xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="one" select="slax-ext:no-rtf(concat(&quot;This &quot;, $how, &quot; that&quot;))"/>
      </xsl:call-template>
      <xsl:variable name="slax-temp-arg-1">
        <one/>
      </xsl:variable>
      <xsl:call-template name="test">
        <xsl:with-param xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="one" select="slax-ext:no-rtf($slax-temp-arg-1)"/>
      </xsl:call-template>
      <xsl:variable name="slax-temp-arg-2">
        <one>two</one>
      </xsl:variable>
      <xsl:call-template name="test">
        <xsl:with-param xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="one" select="slax-ext:no-rtf($slax-temp-arg-2)"/>
      </xsl:call-template>
      <xsl:variable name="slax-temp-arg-3">
        <one>
          <two>two</two>
        </one>
      </xsl:variable>
      <xsl:call-template name="test">
        <xsl:with-param xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="one" select="slax-ext:no-rtf($slax-temp-arg-3)"/>
      </xsl:call-template>
    </op-script-results>
  </xsl:template>
  <xsl:template name="test">
    <xsl:param name="one" select="&quot;null&quot;"/>
    <output>
      <xsl:copy-of select="$one"/>
    </output>
  </xsl:template>
</xsl:stylesheet>
