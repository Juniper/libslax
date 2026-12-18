<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform">

  <xsl:import href="pin_08.219_imp3.xsl"/>

  <xsl:template match="x"><a2-x><xsl:apply-imports/></a2-x></xsl:template>
  <xsl:template match="z"><a2-z p="{@n}"><xsl:apply-imports/></a2-z></xsl:template>
</xsl:stylesheet>
