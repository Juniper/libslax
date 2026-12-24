<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
  <xsl:variable name="g" select="'B'"/>
  <xsl:variable name="h">
    <xsl:value-of select="concat('B', count(//i))"/>
  </xsl:variable>
  <xsl:variable name="k" select="concat('kB-', $j)"/>
  <xsl:variable name="j" select="'jB'"/>
</xsl:stylesheet>
