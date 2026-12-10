<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax="http://xml.libslax.org/slax" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax slax-ext">
  <xsl:param name="full"/>
  <xsl:template match="/">
    <top>
      <xsl:if test="$full">
        <xsl:variable xmlns:slax="http://xml.libslax.org/slax" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="host" select="slax-ext:no-rtf(slax:get-input(&quot;Please enter hostname: &quot;))"/>
        <xsl:variable xmlns:slax="http://xml.libslax.org/slax" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="pass" select="slax-ext:no-rtf(slax:get-secret(&quot;Please enter password: &quot;))"/>
        <host>
          <xsl:value-of select="$host"/>
        </host>
        <pass>
          <xsl:value-of select="$pass"/>
        </pass>
        <xsl:variable name="list-temp-1">
          <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(1, 10)">
            <cmd>
              <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:get-command(&quot;$ &quot;)"/>
            </cmd>
          </xsl:for-each>
        </xsl:variable>
        <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="list" select="slax-ext:no-rtf($list-temp-1)"/>
        <list>
          <xsl:copy-of select="$list"/>
        </list>
      </xsl:if>
    </top>
  </xsl:template>
</xsl:stylesheet>
