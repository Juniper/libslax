<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">
  <xsl:template match="a"><imp-a/></xsl:template>
  <xsl:template match="a" mode="m"><imp-a-m/></xsl:template>
  <!-- t's xsl:apply-imports then uses this rule, so finds imp0's b -->
  <xsl:template match="b"><imp-b><xsl:call-template name="t"/></imp-b></xsl:template>
</xsl:stylesheet>
