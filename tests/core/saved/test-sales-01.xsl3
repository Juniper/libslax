<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns="http://www.w3.org/Graphics/SVG/SVG-19990812.dtd" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:output method="xml" indent="yes" media-type="image/svg"/>
  <xsl:template match="/">
    <svg version="1" width="3in" height="3in">
      <g style="stroke: #000000">
        <!-- draw the axes -->
        <line x1="0" x2="150" y1="150" y2="150"/>
        <line x1="0" x2="0" y1="0" y2="150"/>
        <text x="0" y="10">Revenue</text>
        <text x="150" y="165">Division</text>
        <xsl:for-each select="sales/division">
          <!-- define some useful variables -->
          <!-- the bar's x position -->
          <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="pos" select="slax-ext:no-rtf((position() * 40) - 30)"/>
          <!-- the bar's height -->
          <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="height" select="slax-ext:no-rtf(revenue * 10)"/>
          <!-- the rectangle -->
          <rect x="{$pos}" y="{150 - $height}" width="20" height="{$height}"/>
          <!-- the text label -->
          <text x="{$pos}" y="165">
            <xsl:value-of select="@id"/>
          </text>
          <!-- the bar value -->
          <text x="{$pos}" y="{145 - $height}">
            <xsl:value-of select="revenue"/>
          </text>
        </xsl:for-each>
      </g>
    </svg>
  </xsl:template>
</xsl:stylesheet>
