<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
  <!-- Attribute values holding both quote characters (todo V43).  The
SLAX writer escapes the double quotes, so the .slax2 output parses
back.  Expected output:

  <out v="x&amp;y&quot;q'" w="a\b&quot;c'hand" s="one&quot;two"
       t="three'four">p"q'r</out> -->
  <xsl:template match="/">
    <out v="x&amp;y&quot;q'" w="a\b&quot;c'{doc/thing}" s="one&quot;two" t="three'four">p"q'r</out>
  </xsl:template>
</xsl:stylesheet>
