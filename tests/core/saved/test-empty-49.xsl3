<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="slax">
  <!-- Appending an mvar to itself copies its content once, rather than
chasing the copies it is adding (todo T99).  Expected output:

  <out><a/><b/><a/><b/><a/><a/></out> -->
  <xsl:template match="/">
    <xsl:variable name="m" mutable="yes">
      <a/>
    </xsl:variable>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="m">
      <b/>
    </slax:append-to-variable>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="m" select="$m"/>
    <slax:append-to-variable xmlns:slax="http://xml.libslax.org/slax" name="m" select="$m/a"/>
    <out>
      <xsl:copy-of select="$m"/>
    </out>
  </xsl:template>
</xsl:stylesheet>
