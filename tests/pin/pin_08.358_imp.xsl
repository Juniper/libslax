<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">
  <xsl:template match="a"><imp-a n="{count(*)}"/></xsl:template>
  <xsl:template match="b"><imp-b><xsl:call-template name="t"/></imp-b></xsl:template>
</xsl:stylesheet>
