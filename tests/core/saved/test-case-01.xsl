<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:xutil="http://xml.libslax.org/xutil" version="1.0" extension-element-prefixes="xutil">
  <xsl:variable name="words">
    <one>the end</one>
    <two>the-great escape</two>
    <three>
      <xsl:text>  leading and trailing  </xsl:text>
    </three>
    <four>ALREADY UPPER</four>
    <five>single</five>
  </xsl:variable>
  <xsl:template match="/">
    <top>
      <xsl:for-each select="$words/*">
        <xsl:element name="{name()}">
          <input>
            <xsl:value-of select="."/>
          </input>
          <upper>
            <xsl:value-of select="xutil:case(., &quot;upper&quot;)"/>
          </upper>
          <lower>
            <xsl:value-of select="xutil:case(., &quot;lower&quot;)"/>
          </lower>
          <cap>
            <xsl:value-of select="xutil:case(., &quot;cap&quot;)"/>
          </cap>
          <caps>
            <xsl:value-of select="xutil:case(., &quot;caps&quot;)"/>
          </caps>
          <camel>
            <xsl:value-of select="xutil:case(., &quot;camel&quot;)"/>
          </camel>
          <snake>
            <xsl:value-of select="xutil:case(., &quot;snake&quot;)"/>
          </snake>
        </xsl:element>
      </xsl:for-each>
    </top>
  </xsl:template>
</xsl:stylesheet>
