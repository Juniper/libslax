<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<xsl:stylesheet xmlns:xsl="http://www.w3.org/1999/XSL/Transform" version="1.0">
  <!-- Attribute values with operators the attribute grammar takes only
inside parens or brackets (todo V29, V30): "div", "mod", "&&",
"||", "==", ">", "!=".  The SLAX writer adds the parens these need,
so the .slax2 output parses back.  "div" and "mod" stay attribute
names outside parens.  Expected output:

  <out a="Infinity" b="-Infinity" c="1" d="3z" e="false" f="true"
       g="true" h="true" i="true" j="w0.25z" k="12" l="3x"
       m="(2" div="1" mod="m"/> -->
  <xsl:template match="/">
    <out a="{(1 div 0)}" b="{(1 div - 0)}" c="{(7 mod 3)}" d="{concat(9 div 3, &quot;z&quot;)}" e="{(1 and 0)}" f="{(1 or 0)}" g="{(doc/a = 10)}" h="{(doc/b &gt; 11)}" i="{(doc/a != 2)}" j="w{(1 div 4)}z" k="{doc/*[2 div 2 + 4]}" l="{(1 + 2)}x" m="{(concat(&quot;(&quot;, 4 div 2))}" div="1" mod="m"/>
  </xsl:template>
</xsl:stylesheet>
