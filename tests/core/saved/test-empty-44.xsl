<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
  <!-- Regression test: same forward-reference case as test-empty-43,
but for a template's own "match" pattern, whose prefix is bound
by a "ns" declared inside the template body that follows. -->
  <xsl:template xmlns:e="http://example.com/e" match="doc/e:foo">
    <matched/>
  </xsl:template>
</xsl:stylesheet>
