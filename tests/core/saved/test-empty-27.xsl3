<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:redirect="org.apache.xalan.xslt.extensions.Redirect" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="redirect slax-ext slax">
  <xsl:variable name="test-temp-1">
    <x>ManManMan</x>
    <x>Fish Sauce</x>
    <x>amazingly awesome sizabilities</x>
  </xsl:variable>
  <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="test" select="slax-ext:no-rtf($test-temp-1)"/>
  <xsl:template match="/">
    <out>
      <in>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:base64-encode(&quot;ManManMan&quot;)"/>
      </in>
      <out>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:base64-decode(&quot;TWFuTWFuTWFu&quot;)"/>
      </out>
      <xsl:variable name="slax-dot-1" select="."/>
      <xsl:for-each select="$test/x">
        <xsl:variable name="in" select="."/>
        <xsl:for-each select="$slax-dot-1">
          <xsl:variable xmlns:slax="http://xml.libslax.org/slax" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="enc" select="slax-ext:no-rtf(slax:base64-encode($in))"/>
          <xsl:variable xmlns:slax="http://xml.libslax.org/slax" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="dec" select="slax-ext:no-rtf(slax:base64-decode($in))"/>
          <test>
            <in>
              <xsl:value-of select="$in"/>
            </in>
            <enc>
              <xsl:value-of select="$enc"/>
            </enc>
            <dec>
              <xsl:value-of select="$dec"/>
            </dec>
          </test>
        </xsl:for-each>
      </xsl:for-each>
      <redirect:write href="hello.txt" method="text">
        <xsl:text>Hello, World!
</xsl:text>
      </redirect:write>
      <test>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:document(&quot;hello.txt&quot;)"/>
      </test>
      <redirect:write href="hello.txt" method="text">
        <xsl:text>TWFuTWFuTWFu</xsl:text>
      </redirect:write>
      <xsl:variable name="opts-temp-2">
        <format>base64</format>
        <encoding>utf-8</encoding>
        <non-xml>X</non-xml>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="opts" select="slax-ext:no-rtf($opts-temp-2)"/>
      <test2>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:document(&quot;hello.txt&quot;, $opts)"/>
      </test2>
      <redirect:write href="hello.txt" method="text">
        <xsl:text>AQwQaAECBXkgc291EAoGAQwMBQ4K</xsl:text>
      </redirect:write>
      <test3>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:document(&quot;hello.txt&quot;, $opts)"/>
      </test3>
      <xsl:variable name="opts3-temp-3">
        <format>base64</format>
        <encoding>utf-8</encoding>
        <non-xml>က</non-xml>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="opts3" select="slax-ext:no-rtf($opts3-temp-3)"/>
      <test3>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:document(&quot;hello.txt&quot;, $opts3)"/>
      </test3>
      <xsl:variable name="opts4-temp-4">
        <format>base64</format>
        <non-xml>
          <xsl:text></xsl:text>
        </non-xml>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="opts4" select="slax-ext:no-rtf($opts4-temp-4)"/>
      <test4>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:document(&quot;hello.txt&quot;, $opts4)"/>
      </test4>
      <xsl:variable name="opts5-temp-5">
        <format>base64</format>
        <encoding>utf-8</encoding>
        <non-xml>[invalid]</non-xml>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="opts5" select="slax-ext:no-rtf($opts5-temp-5)"/>
      <test5>
        <xsl:value-of xmlns:slax="http://xml.libslax.org/slax" select="slax:document(&quot;hello.txt&quot;, $opts5)"/>
      </test5>
    </out>
  </xsl:template>
</xsl:stylesheet>
