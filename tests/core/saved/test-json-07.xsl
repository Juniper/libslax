<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" xmlns:xutil="http://xml.libslax.org/xutil" xmlns:slax="http://xml.libslax.org/slax" version="1.0" extension-element-prefixes="xutil slax">
  <!-- JSON output of values with no bare form, names that need escapes,
and control characters.  An empty "number" or "null" value is
written as null, an empty "true" or "false" as its type; a name
repeated into an array is escaped like a single one; a control
character with no short escape becomes \u00XX.  Expected:

{
    "n": null,
    "t": true,
    "f": false,
    "z": null,
    "w": null,
    "q\"x": [
        "1",
        "2"
    ],
    "c": "a\fb\u0001c\u001fd\te",
    "good-as-json": "{ \"good\": null, \"x\": \"1\" }\n"
} -->
  <xsl:output xmlns:slax="http://xml.libslax.org/slax" method="xml" slax:make="json"/>
  <xsl:template match="/">
    <top>
      <n type="number"/>
      <t type="true"/>
      <f type="false"/>
      <z type="null"/>
      <w type="number">
        <xsl:text>  </xsl:text>
      </w>
      <a name="q&quot;x">1</a>
      <a name="q&quot;x">2</a>
      <c>a&#xFFFD;b&#xFFFD;c&#xFFFD;d	e</c>
      <!-- A bare data type on an empty element, from set-node-type() -->
      <xsl:variable name="good">
        <gc>
          <good/>
        </gc>
      </xsl:variable>
      <xsl:value-of select="xutil:set-node-type($good/gc/good, &quot;boolean&quot;)"/>
      <xsl:variable name="w">
        <gw>
          <xsl:copy-of select="$good/gc/good"/>
          <x>1</x>
        </gw>
      </xsl:variable>
      <good-as-json>
        <xsl:value-of select="xutil:xml-to-json($w/gw)"/>
      </good-as-json>
    </top>
  </xsl:template>
</xsl:stylesheet>
