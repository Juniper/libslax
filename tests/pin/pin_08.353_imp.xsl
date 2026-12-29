<?xml version="1.0" encoding="UTF-8"?>
<xsl:stylesheet version="1.0" xmlns:xsl="http://www.w3.org/1999/XSL/Transform"
    xmlns:axsl="urn:alias" xmlns:o="urn:other">

  <!-- Lower precedence: the main stylesheet's alias for urn:alias wins -->
  <xsl:namespace-alias stylesheet-prefix="axsl" result-prefix="o"/>

  <xsl:template match="b">
    <axsl:imp n="{name()}"/>
  </xsl:template>
</xsl:stylesheet>
