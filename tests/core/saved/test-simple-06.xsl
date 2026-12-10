<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:template match="doc">
    <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="location" select="slax-ext:no-rtf(location)"/>
    <top>
      <element attr1="one" attr2="two"/>
      <location state="{$location/state}" zip="{$location/zip5}-{$location/zip4}"/>
      <avt sign="{{here}}"/>
    </top>
  </xsl:template>
</xsl:stylesheet>
