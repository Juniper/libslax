<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:xutil="http://xml.libslax.org/xutil" version="1.0" extension-element-prefixes="xutil">
  <xsl:template match="/">
    <top>
      <!-- * node-type() on values classified while parsing JSON. -->
      <xsl:variable name="foo">
        <two type="number">2</two>
        <pi type="number">3.14</pi>
        <b type="true">true</b>
        <f type="false">false</f>
        <n type="null">null</n>
        <s>hello</s>
      </xsl:variable>
      <two-type>
        <xsl:value-of select="xutil:node-type($foo/two)"/>
      </two-type>
      <pi-type>
        <xsl:value-of select="xutil:node-type($foo/pi)"/>
      </pi-type>
      <b-type>
        <xsl:value-of select="xutil:node-type($foo/b)"/>
      </b-type>
      <f-type>
        <xsl:value-of select="xutil:node-type($foo/f)"/>
      </f-type>
      <n-type>
        <xsl:value-of select="xutil:node-type($foo/n)"/>
      </n-type>
      <s-type>
        <xsl:value-of select="xutil:node-type($foo/s)"/>
      </s-type>
      <!-- * The same classification happens via the runtime
         * json-to-xml() function, including the uint64/double
         * boundary cases that the literal grammar can't reach. -->
      <xsl:variable name="bar" select="xutil:json-to-xml('{ &quot;neg&quot;: -5, &quot;big&quot;: 18446744073709551615, &quot;huge&quot;: 1e300 }')"/>
      <neg-type>
        <xsl:value-of select="xutil:node-type($bar/neg)"/>
      </neg-type>
      <big-type>
        <xsl:value-of select="xutil:node-type($bar/big)"/>
      </big-type>
      <huge-type>
        <xsl:value-of select="xutil:node-type($bar/huge)"/>
      </huge-type>
      <!-- * value-of/copy-of classify a freshly-written node, and that
         * classification survives a later copy-of (xsltCopyTree). -->
      <xsl:variable name="n1" select="4 + 5"/>
      <xsl:variable name="numw">
        <w>
          <num>
            <xsl:value-of select="$n1"/>
          </num>
        </w>
      </xsl:variable>
      <num-dump>
        <xsl:copy-of select="$numw/w/num"/>
      </num-dump>
      <num-type>
        <xsl:value-of select="xutil:node-type($numw/w/num)"/>
      </num-type>
      <xsl:variable name="copy">
        <wrap>
          <xsl:copy-of select="$foo/two"/>
        </wrap>
      </xsl:variable>
      <copy-type>
        <xsl:value-of select="xutil:node-type($copy/wrap/two)"/>
      </copy-type>
      <!-- * Writing a second value into a node that already has
         * content marks it "string", since it's no longer a single
         * scalar value. -->
      <xsl:variable name="mixed">
        <m>
          <node>
            <xsl:value-of select="$n1"/>
            <xsl:value-of select="concat(&quot;x&quot;, &quot;&quot;)"/>
          </node>
        </m>
      </xsl:variable>
      <mixed-type>
        <xsl:value-of select="xutil:node-type($mixed/m/node)"/>
      </mixed-type>
      <!-- * set-node-type() round-trips a valid type name and rejects
         * an invalid one, leaving the node's type unset. -->
      <xsl:variable name="good">
        <gc>
          <good/>
        </gc>
      </xsl:variable>
      <xsl:value-of select="xutil:set-node-type($good/gc/good, &quot;boolean&quot;)"/>
      <good-type>
        <xsl:value-of select="xutil:node-type($good/gc/good)"/>
      </good-type>
      <xsl:variable name="bad">
        <bc>
          <bad/>
        </bc>
      </xsl:variable>
      <xsl:value-of select="xutil:set-node-type($bad/bc/bad, &quot;not-a-type&quot;)"/>
      <bad-type>
        <xsl:value-of select="xutil:node-type($bad/bc/bad)"/>
      </bad-type>
      <!-- * xml-to-json() writes a value bare (unquoted) when the node
         * has no "type" attribute but carries a recorded data type;
         * JSON built through json-to-xml()/the literal grammar still
         * round-trips through its own "type" attribute as before. -->
      <value-as-json>
        <xsl:value-of select="xutil:xml-to-json($copy/wrap)"/>
      </value-as-json>
      <xsl:variable name="foow">
        <fw>
          <xsl:copy-of select="$foo"/>
        </fw>
      </xsl:variable>
      <foo-as-json>
        <xsl:value-of select="xutil:xml-to-json($foow/fw)"/>
      </foo-as-json>
    </top>
  </xsl:template>
</xsl:stylesheet>
