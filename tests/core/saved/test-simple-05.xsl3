<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:param name="fido"/>
  <xsl:variable name="bone"/>
  <xsl:template match="doc">
    <top>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="dot" select="slax-ext:no-rtf(.)"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="location" select="slax-ext:no-rtf($dot/@location)"/>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="message" select="slax-ext:no-rtf(concat(&quot;We are in &quot;, $location, &quot; now.&quot;))"/>
      <fido>
        <xsl:value-of select="$fido"/>
      </fido>
      <message>
        <xsl:value-of select="$message"/>
      </message>
      <this>
        <xsl:value-of select="this"/>
      </this>
    </top>
  </xsl:template>
</xsl:stylesheet>
