<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax="http://xml.libslax.org/slax" xmlns:xutil="http://xml.libslax.org/xutil" version="1.0" extension-element-prefixes="slax xutil">
  <xsl:variable name="count" select="10"/>
  <xsl:variable name="input">
    <order>
      <fries type="number">
        <xsl:value-of select="1"/>
      </fries>
      <burger>
        <cheese>pepper jack</cheese>
        <cheese>american</cheese>
        <tomato>sliced</tomato>
      </burger>
      <fries type="number">
        <xsl:value-of select="2"/>
      </fries>
    </order>
    <tax type="number">
      <xsl:value-of select="4000"/>
    </tax>
    <order>
      <water>flat</water>
      <sandwich>
        <fish>grouper</fish>
      </sandwich>
    </order>
  </xsl:variable>
  <xsl:template match="/">
    <top>
      <xsl:variable name="full">
        <full>
          <xsl:for-each xmlns:slax="http://xml.libslax.org/slax" select="slax:build-sequence(0, $count)">
            <xsl:copy-of select="$input"/>
          </xsl:for-each>
        </full>
      </xsl:variable>
      <input>
        <xsl:copy-of select="$input"/>
      </input>
      <output>
        <xsl:copy-of select="$full"/>
      </output>
      <json>
        <xsl:value-of select="xutil:xml-to-json($input)"/>
      </json>
      <full>
        <xsl:value-of select="xutil:xml-to-json($full)"/>
      </full>
    </top>
  </xsl:template>
</xsl:stylesheet>
