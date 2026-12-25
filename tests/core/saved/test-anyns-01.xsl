<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:a="urn:a" version="1.0">
  <xsl:template match="/">
    <out>
      <xsl:apply-templates select="doc/*:foo"/>
      <xsl:apply-templates select="doc/bar/@*:tag"/>
      <count-any>
        <xsl:value-of select="count(doc/*:foo)"/>
      </count-any>
      <count-plain>
        <xsl:value-of select="count(doc/foo)"/>
      </count-plain>
      <count-wild>
        <xsl:value-of select="count(doc/*)"/>
      </count-wild>
      <count-ns-wild>
        <xsl:value-of select="count(doc/a:*)"/>
      </count-ns-wild>
    </out>
  </xsl:template>
  <xsl:template match="foo">
    <plain>
      <xsl:value-of select="@n"/>
    </plain>
  </xsl:template>
  <xsl:template match="*:foo">
    <any>
      <xsl:value-of select="@n"/>
    </any>
  </xsl:template>
  <xsl:template match="@*:tag">
    <tag>
      <xsl:value-of select="."/>
    </tag>
  </xsl:template>
</xsl:stylesheet>
