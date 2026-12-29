<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">

  <xsl:template match="/" mode="m"><i-m><xsl:apply-templates mode="m"/></i-m></xsl:template>
  <xsl:template match="/"><i-root/></xsl:template>
</xsl:stylesheet>
