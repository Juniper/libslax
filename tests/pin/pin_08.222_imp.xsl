<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">

  <xsl:template match="y">
    <xsl:param name="p" select="'dflt'"/>
    <i-y p="{$p}"/>
  </xsl:template>
</xsl:stylesheet>
