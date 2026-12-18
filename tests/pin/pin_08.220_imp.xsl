<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">

  <xsl:template match="/">
    <b1-root><xsl:apply-templates select="top/*"/></b1-root>
  </xsl:template>
  <xsl:template match="top/x"><b1-px/></xsl:template>
  <xsl:template match="z/c/text()"><b1-t><xsl:value-of select="."/></b1-t></xsl:template>
  <xsl:template match="*" mode="q"><b1-q n="{@n}"/></xsl:template>
</xsl:stylesheet>
