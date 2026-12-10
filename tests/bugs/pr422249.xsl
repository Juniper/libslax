<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:template match="/">
    <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="configuration" select="slax-ext:no-rtf(configuration)"/>
    <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="a" select="slax-ext:no-rtf($configuration/descendant-or-self::*/*[@junos:changed])"/>
    <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="b" select="slax-ext:no-rtf(descendant-or-self::node()/*[@junos:changed])"/>
    <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="c" select="slax-ext:no-rtf($configuration/descendant-or-self::node()/*[@junos:changed])"/>
  </xsl:template>
</xsl:stylesheet>
