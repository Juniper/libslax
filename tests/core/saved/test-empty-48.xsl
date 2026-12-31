<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:f="urn:f" xmlns:slax-func="http://exslt.org/functions" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="slax-func slax">
  <!-- A function's result is a local mvar it appended to; the mvar's
content must outlive the function's scope (todo T98).  Expected
output:

  <out xmlns:f="urn:f"><x n="1"/><fq/><fr/><fq/><t>ab</t>
    <m><x n="3"/><fq/><fr/></m><x n="1"/><fq/><fr/>
    <x n="2"/><fq/><fr/></out> -->
  <slax-func:function xmlns:slax-func="http://exslt.org/functions" name="f:one">
    <xsl:param name="n"/>
    <xsl:variable name="q" mutable="yes">
      <x n="{$n}"/>
    </xsl:variable>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="q">
      <fq/>
    </slax:append-to-variable>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="q">
      <fr/>
    </slax:append-to-variable>
    <slax-func:result xmlns:slax-func="http://exslt.org/functions" select="$q"/>
  </slax-func:function>
  <slax-func:function xmlns:slax-func="http://exslt.org/functions" name="f:two">
    <xsl:variable name="s" mutable="yes">
      <s/>
    </xsl:variable>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="s" select="f:one(2)"/>
    <slax-func:result xmlns:slax-func="http://exslt.org/functions" select="$s/fq"/>
  </slax-func:function>
  <slax-func:function xmlns:slax-func="http://exslt.org/functions" name="f:three">
    <xsl:variable name="t" select="&quot;a&quot;" mutable="yes"/>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="t" select="&quot;b&quot;"/>
    <slax-func:result xmlns:slax-func="http://exslt.org/functions" select="$t"/>
  </slax-func:function>
  <xsl:template match="/">
    <xsl:variable name="v" select="f:one(1)"/>
    <xsl:variable name="m" mutable="yes">
      <a/>
    </xsl:variable>
    <slax:set-variable xmlns:slax="http://xml.libslax.org/slax" name="m" select="f:one(3)"/>
    <out>
      <xsl:copy-of select="$v"/>
      <xsl:copy-of select="f:two()"/>
      <t>
        <xsl:value-of select="f:three()"/>
      </t>
      <m>
        <xsl:copy-of select="$m"/>
      </m>
      <xsl:variable name="slax-dot-1" select="."/>
      <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(1, 2)">
        <xsl:variable name="i" select="."/>
        <xsl:for-each select="$slax-dot-1">
          <xsl:copy-of select="f:one($i)"/>
        </xsl:for-each>
      </xsl:for-each>
    </out>
  </xsl:template>
</xsl:stylesheet>
