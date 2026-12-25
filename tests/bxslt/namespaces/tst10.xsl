<xsl:transform
  xmlns:xsl="http://www.w3.org/1999/XSL/Transform"
  version="1.0">

  <xsl:output method="text"/>

  <xsl:template match="/">
    <xsl:apply-templates select="descendant::*[local-name()='foo']"/>
    <xsl:apply-templates
       select="descendant::*[local-name()='bar']/@*[local-name()='tag']"/>
  </xsl:template>

  <xsl:template match="foo">
    <xsl:text>PLAIN(</xsl:text><xsl:value-of select="@n"/><xsl:text>)
</xsl:text>
  </xsl:template>

  <xsl:template match="*:foo">
    <xsl:text>ANY(</xsl:text><xsl:value-of select="@n"/><xsl:text>)
</xsl:text>
  </xsl:template>

  <xsl:template match="@*:tag">
    <xsl:text>TAG=</xsl:text><xsl:value-of select="."/><xsl:text>
</xsl:text>
  </xsl:template>

</xsl:transform>
