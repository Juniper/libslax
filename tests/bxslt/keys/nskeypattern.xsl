<xsl:stylesheet version="1.0"
    xmlns:xsl="http://www.w3.org/1999/XSL/Transform"
    xmlns:my="http://example.org/my">

<xsl:key name="my:idkey" match="div" use="@id"/>

<xsl:template match="/">
  <out><xsl:apply-templates select="//div"/></out>
</xsl:template>

<xsl:template match="key('my:idkey', 'lookup')">
  <matched id="{@id}"/>
</xsl:template>

<xsl:template match="div">
  <other id="{@id}"/>
</xsl:template>

</xsl:stylesheet>
