<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:p="urn:p" xmlns:q="urn:q" xmlns:xutil="http://xml.libslax.org/xutil" version="1.0" extension-element-prefixes="xutil">
  <!-- The set functions compare an element's attributes, in any order,
by name, namespace and value (todo V46), and an element's own
namespace.  Expected output:

  <top xmlns:p="urn:p" xmlns:q="urn:q">
    <common><x k="2" j="3"/><y j="3" k="2"/><w p:k="1"/><p:e/></common>
    <distinct><x k="1"/><z/><v p:k="1"/><p:f/></distinct>
  </top> -->
  <xsl:variable name="a">
    <x k="1"/>
    <x k="2" j="3"/>
    <y j="3" k="2"/>
    <z/>
    <w p:k="1"/>
    <v p:k="1"/>
    <p:e/>
    <p:f/>
  </xsl:variable>
  <xsl:variable name="b">
    <x k="2"/>
    <x j="3" k="2"/>
    <y k="2" j="3"/>
    <z q="1"/>
    <w p:k="1"/>
    <v q:k="1"/>
    <p:e/>
    <q:f/>
  </xsl:variable>
  <xsl:template match="/">
    <top>
      <common>
        <xsl:copy-of select="xutil:common($a/*, $b/*)"/>
      </common>
      <distinct>
        <xsl:copy-of select="xutil:distinct($a/*, $b/*)"/>
      </distinct>
    </top>
  </xsl:template>
</xsl:stylesheet>
