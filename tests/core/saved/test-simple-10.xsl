<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="slax">
  <!-- slax:build-sequence() is written back as "..." only as the whole
select of a "for" or "for-each" (todo V12); elsewhere the parser
rejects "...", so the call is kept. -->
  <xsl:template match="/">
    <xsl:variable xmlns:slax="http://xml.libslax.org/slax" name="l5" select="slax:build-sequence(1, 4)"/>
    <out n="{count(slax:build-sequence(2, 3))}">
      <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(1, 3)">
        <a>
          <xsl:value-of select="."/>
        </a>
      </xsl:for-each>
      <xsl:variable name="slax-dot-1" select="."/>
      <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(1, count($l5))">
        <xsl:variable name="i" select="."/>
        <xsl:for-each select="$slax-dot-1">
          <b>
            <xsl:value-of select="$i"/>
          </b>
        </xsl:for-each>
      </xsl:for-each>
      <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(1, 3)[. &gt; 1]">
        <c>
          <xsl:value-of select="."/>
        </c>
      </xsl:for-each>
      <xsl:for-each select="$l5">
        <d>
          <xsl:value-of select="."/>
        </d>
      </xsl:for-each>
    </out>
  </xsl:template>
</xsl:stylesheet>
