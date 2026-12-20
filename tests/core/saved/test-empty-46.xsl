<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:a="urn:a" xmlns:b="urn:b" xmlns:c="urn:c" xmlns:d="urn:d" xmlns:e="urn:e" xmlns:f="urn:f" xmlns:g="urn:g" version="1.0">
  <!-- Namespace pruning with "-&#2d;remove-unused" (see test-empty-46.pin-opts).
Used: p (child element), q and b (attributes only), a (inherited,
child element), c (XPath only), d (AVT XPath only).  Unused: r, and
e, f, g, which appear only in a computed name, a string literal, or
an element name. -->
  <xsl:variable name="src">
    <src xmlns:c="urn:c">
      <c:x/>
    </src>
  </xsl:variable>
  <xsl:template match="/">
    <top xmlns:p="urn:p" xmlns:q="urn:q" xmlns:r="urn:r">
      <p:child b:att="1"/>
      <plain q:att="2"/>
      <sel val="{count(d:none)}"/>
      <xsl:copy-of select="$src/src/c:x"/>
      <xsl:element name="e:made">
        <xsl:attribute name="e:at">
          <xsl:text>v</xsl:text>
        </xsl:attribute>
      </xsl:element>
      <s v="f:x" w="{child::g}"/>
      <a:in/>
    </top>
  </xsl:template>
</xsl:stylesheet>
