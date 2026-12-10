<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax="http://xml.libslax.org/slax" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax slax-ext">
  <xsl:variable name="test" select="&quot;global&quot;" mutable="yes"/>
  <xsl:template match="test">
    <xsl:choose>
      <xsl:when test="not(a)">
        <z1/>
      </xsl:when>
      <xsl:when test="not(a) and not(b) and not(c) or not(d)">
        <z/>
      </xsl:when>
      <xsl:when test="not((a and b and c))">
        <y/>
      </xsl:when>
      <xsl:when test="not(a and b and c)">
        <x/>
      </xsl:when>
      <xsl:when test="not(a/b/c)">
        <w/>
      </xsl:when>
      <xsl:when test="not(child::b)">
        <v/>
      </xsl:when>
      <xsl:when test="not(a/b/c[d])">
        <u/>
      </xsl:when>
      <xsl:when test="not(a) + b + c">
        <t/>
      </xsl:when>
      <xsl:when test="not(a/b/@c)">
        <s/>
      </xsl:when>
    </xsl:choose>
  </xsl:template>
  <xsl:template match="/">
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="test" select="&quot;-yes&quot;"/>
    <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="t1" select="slax-ext:no-rtf($test)"/>
    <top>
      <t1>
        <xsl:value-of select="$t1"/>
      </t1>
      <xsl:if test="true()">
        <xsl:variable name="test" select="&quot;local1&quot;" mutable="yes"/>
        <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="test" select="&quot;-yes&quot;"/>
        <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="t2" select="slax-ext:no-rtf($test)"/>
        <t2>
          <xsl:value-of select="$t2"/>
        </t2>
      </xsl:if>
      <xsl:if test="true()">
        <xsl:variable name="test" select="&quot;local2&quot;" mutable="yes"/>
        <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="test" select="&quot;-yes&quot;"/>
        <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="t3" select="slax-ext:no-rtf($test)"/>
        <t3>
          <xsl:value-of select="$t3"/>
        </t3>
      </xsl:if>
    </top>
  </xsl:template>
</xsl:stylesheet>
