<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:redirect="org.apache.xalan.xslt.extensions.Redirect" xmlns:saxon="http://icl.com/saxon" version="1.0" extension-element-prefixes="redirect saxon">
  <xsl:template match="/">
    <out>
      <!-- * redirect:write resolves href against the current directory,
	 * while document() resolves its argument against the stylesheet's
	 * own directory; saxon:systemId() gives that directory (it's the
	 * same one test-empty.xml, the input file, lives in), so href and
	 * the document() argument can be made to name the same real file. -->
      <xsl:variable name="dir" select="substring-before(saxon:systemId(), &quot;test-empty.xml&quot;)"/>
      <xsl:variable name="name" select="&quot;test-empty-47-data.xml&quot;"/>
      <xsl:variable name="href" select="concat($dir, $name)"/>
      <redirect:write href="{$href}" method="text">
        <xsl:text>&lt;data&gt;first&lt;/data&gt;</xsl:text>
      </redirect:write>
      <xsl:variable name="a" select="document($name)"/>
      <a-text>
        <xsl:value-of select="$a/data"/>
      </a-text>
      <a-id>
        <xsl:value-of select="generate-id($a)"/>
      </a-id>
      <redirect:write href="{$href}" method="text">
        <xsl:text>&lt;data&gt;second&lt;/data&gt;</xsl:text>
      </redirect:write>
      <xsl:variable name="b" select="document($name)"/>
      <b-text>
        <xsl:value-of select="$b/data"/>
      </b-text>
      <b-id>
        <xsl:value-of select="generate-id($b)"/>
      </b-id>
      <same-id>
        <xsl:value-of select="boolean(generate-id($a) = generate-id($b))"/>
      </same-id>
      <same-text>
        <xsl:value-of select="boolean($a/data = $b/data)"/>
      </same-text>
    </out>
  </xsl:template>
</xsl:stylesheet>
