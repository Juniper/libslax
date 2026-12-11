<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
  <!-- Regression test: same forward-reference case as test-empty-43,
but for a dynamic "element" statement's name expression and a
dynamic "attribute" statement's name expression, each bound by
a "ns" declared inside the block that follows it. -->
  <xsl:template match="/">
    <top>
      <xsl:element xmlns:e="http://exslt.org/common" name="{e:object-type(1)}">
        <xsl:attribute xmlns:e="http://exslt.org/common" name="{e:object-type(&quot;y&quot;)}">
          <xsl:text>val</xsl:text>
        </xsl:attribute>
      </xsl:element>
    </top>
  </xsl:template>
</xsl:stylesheet>
