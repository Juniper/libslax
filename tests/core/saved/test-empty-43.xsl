<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
  <!-- Regression test: a prefix used in a construct's own header
expression ("if"'s test), bound by a "ns" declared inside the
block that follows.  This forward reference used to fail with
"unknown prefix" because the namespace check ran before the
"ns" statement was parsed. -->
  <xsl:template match="/">
    <top>
      <xsl:choose>
        <xsl:when xmlns:e="http://exslt.org/common" test="e:object-type(&quot;x&quot;) = &quot;string&quot;">
          <yes/>
        </xsl:when>
        <xsl:otherwise>
          <no/>
        </xsl:otherwise>
      </xsl:choose>
    </top>
  </xsl:template>
</xsl:stylesheet>
