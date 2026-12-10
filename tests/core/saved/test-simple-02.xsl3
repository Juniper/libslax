<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:output indent="yes"/>
  <xsl:variable name="one" select="1"/>
  <xsl:variable name="two" select="2"/>
  <xsl:variable name="global-temp-1">
    <xsl:choose>
      <xsl:when test="$one = $two">
        <answer>one</answer>
      </xsl:when>
      <xsl:otherwise>
        <answer>two</answer>
      </xsl:otherwise>
    </xsl:choose>
  </xsl:variable>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="global" select="slax-ext:no-rtf($global-temp-1)"/>
  <xsl:template match="doc">
    <top>
      <xsl:call-template name="grand"/>
      <xsl:variable name="a-temp-2">
        <xsl:call-template name="foo">
          <xsl:with-param name="min" select="10"/>
          <xsl:with-param name="max" select="15"/>
        </xsl:call-template>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="a" select="slax-ext:no-rtf($a-temp-2)"/>
      <xsl:variable name="b" select="&quot;10&quot;"/>
      <fish>
        <xsl:value-of select="fish"/>
      </fish>
      <trout>
        <xsl:value-of select="trout"/>
      </trout>
      <a>
        <xsl:copy-of select="$a"/>
      </a>
      <b>
        <xsl:value-of select="$b + 10"/>
      </b>
      <xsl:call-template name="foo">
        <xsl:with-param name="min" select="1"/>
        <xsl:with-param name="max" select="5"/>
      </xsl:call-template>
      <finale>ta da</finale>
    </top>
  </xsl:template>
  <xsl:template name="foo">
    <xsl:param name="min"/>
    <xsl:param name="max"/>
    <xsl:call-template name="goo">
      <xsl:with-param xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="name" select="slax-ext:no-rtf($min)"/>
    </xsl:call-template>
    <xsl:if test="$min &lt; $max">
      <xsl:call-template name="foo">
        <xsl:with-param xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="min" select="slax-ext:no-rtf($min + 1)"/>
        <xsl:with-param name="max" select="$max"/>
      </xsl:call-template>
    </xsl:if>
  </xsl:template>
  <xsl:template name="goo">
    <xsl:param name="name"/>
    <number>
      <xsl:value-of select="$name"/>
    </number>
  </xsl:template>
  <xsl:template name="grand">
    <just>grand</just>
  </xsl:template>
</xsl:stylesheet>
