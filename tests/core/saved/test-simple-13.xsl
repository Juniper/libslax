<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <!-- The "slax-ext" prefix is reserved, like "slax": the SLAX writer
leaves out its "ns" statement, so the parser supplies it for an
unbound function call (todo V61).  Expected output:

  <out><a>10</a><n>1</n><s>str</s></out> -->
  <xsl:template match="/">
    <xsl:variable name="v">
      <x>
        <xsl:value-of select="doc/a"/>
      </x>
    </xsl:variable>
    <out>
      <a>
        <xsl:value-of select="slax-ext:no-rtf($v)/x"/>
      </a>
      <n>
        <xsl:value-of select="count(slax-ext:no-rtf($v)/x)"/>
      </n>
      <s>
        <xsl:value-of select="slax-ext:no-rtf(&quot;str&quot;)"/>
      </s>
    </out>
  </xsl:template>
</xsl:stylesheet>
