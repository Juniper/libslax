<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">

  <xsl:template match="x"><a1-x><xsl:apply-imports/></a1-x></xsl:template>
  <xsl:template match="y"><a1-y/></xsl:template>
  <xsl:template match="z"><a1-z/></xsl:template>
  <xsl:template match="x" mode="m"><a1-mx/></xsl:template>
</xsl:stylesheet>
