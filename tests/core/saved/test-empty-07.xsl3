<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:variable name="v1" select="&quot;before{during}after&quot;"/>
  <xsl:variable name="v2" select="&quot;two&quot;"/>
  <xsl:variable name="e0-temp-1">
    <e1 a1="start{{a}}{$v1}-{{b}}-{$v2}{{c}}end"/>
  </xsl:variable>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="e0" select="slax-ext:no-rtf($e0-temp-1)"/>
  <xsl:variable name="e0a-temp-2">
    <e1 a1="{{a}}{$v1}-{{b}}-{$v2}{{c}}"/>
  </xsl:variable>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="e0a" select="slax-ext:no-rtf($e0a-temp-2)"/>
  <xsl:variable name="e1-temp-3">
    <e1 a1="{$v1}-{{x}}-{$v2}"/>
  </xsl:variable>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="e1" select="slax-ext:no-rtf($e1-temp-3)"/>
  <xsl:variable name="e2-temp-4">
    <e2 a1="{substring-before($v1, &quot;{&quot;)}-{$v2}"/>
  </xsl:variable>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="e2" select="slax-ext:no-rtf($e2-temp-4)"/>
  <xsl:template match="/">
    <top>
      <xsl:copy-of select="$e0"/>
      <xsl:copy-of select="$e1"/>
      <xsl:copy-of select="$e2"/>
    </top>
  </xsl:template>
</xsl:stylesheet>
