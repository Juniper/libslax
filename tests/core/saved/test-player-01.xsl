<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" version="1.0" extension-element-prefixes="slax-ext">
  <xsl:output indent="yes"/>
  <xsl:template match="/roster">
    <out>
      <xsl:variable name="x-temp-1">
        <xsl:apply-templates/>
      </xsl:variable>
      <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="x" select="slax-ext:no-rtf($x-temp-1)"/>
      <x>
        <xsl:copy-of select="$x"/>
      </x>
    </out>
  </xsl:template>
  <xsl:template match="player">
    <xsl:if test="salary">
      <player last="{last}" first="{first}">
        <salary>
          <xsl:value-of select="salary"/>
        </salary>
        <xsl:variable xmlns:slax-ext="http://xmlsoft.org/XSLT/namespace" name="salary" select="slax-ext:no-rtf(salary)"/>
        <count>
          <xsl:value-of select="count(../player[salary &gt; $salary])"/>
        </count>
      </player>
    </xsl:if>
  </xsl:template>
  <xsl:template match="text()"/>
</xsl:stylesheet>
