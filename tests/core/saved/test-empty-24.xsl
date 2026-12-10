<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:xutil="http://xml.libslax.org/xutil" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="xutil slax-ext">
  <xsl:template match="/">
    <out>
      <xsl:variable name="test" select="&quot;&lt;test&gt;&lt;one&gt;1&lt;/one&gt;&lt;/test&gt;&quot;"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="res" select="slax-ext:no-rtf(xutil:string-to-xml($test))"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="r2" select="slax-ext:no-rtf(xutil:string-to-xml(&quot;&lt;a&gt;&quot;, &quot;&lt;b&gt;&quot;, &quot;&lt;c&gt;&quot;, $test, &quot;&lt;/c&gt;&quot;, &quot;&lt;/b&gt;&quot;, &quot;&lt;/a&gt;&quot;))"/>
      <one>
        <res>
          <xsl:copy-of select="$res"/>
        </res>
        <r2>
          <xsl:copy-of select="$r2"/>
        </r2>
      </one>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="ores" select="slax-ext:no-rtf(xutil:xml-to-string($res))"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="or2" select="slax-ext:no-rtf(xutil:xml-to-string($r2))"/>
      <two>
        <ores>
          <xsl:value-of select="$ores"/>
        </ores>
        <or2>
          <xsl:value-of select="$or2"/>
        </or2>
      </two>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="xres" select="slax-ext:no-rtf(xutil:string-to-xml($ores))"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="xr2" select="slax-ext:no-rtf(xutil:string-to-xml($or2))"/>
      <three>
        <xres>
          <xsl:copy-of select="$xres"/>
        </xres>
        <xr2>
          <xsl:copy-of select="$xr2"/>
        </xr2>
      </three>
    </out>
  </xsl:template>
</xsl:stylesheet>
