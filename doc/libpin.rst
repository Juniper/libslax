libpin -- XML Input Library
===========================

Overview
--------

libpin is a fast, memory-efficient XML processing library built on top of
parrotdb's paged memory-mapped storage.  Its name mirrors its sibling
project libxo (XML output): where libxo emits structured data, libpin
ingests it.

The library has three broad goals:

* Parse XML faster than libxml2 by leaning heavily on ``memchr`` to skip
  between ``<`` and ``>`` delimiters, achieving roughly 0.5 GB/s of
  tokenized XML on modest hardware.

* Store parsed documents in a compact "tiny tree" representation that uses
  roughly 32 bytes per node versus ~200 bytes for a libxml2 node.

* Support rule-driven, streaming transformation of XML during parsing so
  that large documents can be filtered, re-tagged, or discarded without
  ever materialising the parts that are not needed.

libpin depends on parrotdb for all persistent storage.  It does not depend
on libxml2 or libxslt.


Store and Output
----------------

The libpin store (the tiny tree of ``pin_node_t`` in the parrotdb
segment) holds **input**, plus any content built as the value of a
variable.  It never holds output written to the result.

* **The store keeps the minimum subset of the streaming input** that the
  rulebook can still need.  The compiled rules decide what that subset
  is.
* **Ancestors are always kept.**  Every input element that is still open
  is in the store with its name, namespaces and attributes, so an
  expression can always look upward from the current node.
* **Siblings and children are dropped** as soon as nothing can need them
  any more.  An element's subtree is kept only while something will
  still read it, such as a template body that runs when the element
  closes, a for-each, a sort or a live node-set.
* **Index mode.**  With no rulebook, nothing is dropped and the store
  holds the whole document.  This is the "index" use: parse a fixed
  file once, then run scripts and search paths against the store.
  ``pin_parse_emit`` and ``pin_parse_emit_xml`` dump the store in this
  mode.
* **Output is streamed, never stored.**  Output is written as soon as it
  is produced, through an output sink: a table of callbacks (open,
  attribute, text, close, and so on) plus an opaque pointer.  More than
  one sink can be attached.  The sink, not the engine, decides how
  output is formatted, so sinks other than XML are possible.  Errors go
  through their own callback in the same table, so they can be sent
  somewhere other than the output, such as stderr.
* **Content built for a value is stored, not streamed.**  When a
  variable, parameter or ``mvar`` has a content body (``var $f = {
  <top> name; }``), the content is built in the store as a detached
  fragment, not under any input node.  It lives as long as the
  variable, and it reaches the output only if something copies it
  there.  An ``mvar`` fragment can grow (``append``) or be replaced
  (``set``); output already written to the result can't change.  So
  output always has a destination: the sinks, or a fragment in the
  store.
* **A fragment is a node-set.**  A path may step into it (``$f/top``),
  as under slaxproc's default.  With the rulebook's "rtfs" mode
  (``pin_rulebook_set_rtfs()``, set by "slaxproc --rtfs"), such a
  path is refused at compile time, as XSLT 1.0 does for a result tree
  fragment; ``node-set()`` or ``slax-ext:no-rtf()`` allows it.
* **The sink table is the output API.**  Everything that makes output
  calls the callbacks of the current destination.  One sink writes
  XML to a file; another builds a fragment in the store.  The code
  making the output doesn't know which it has, and replaying stored
  nodes (``copy-of``, a store dump) is a walk that calls the same
  callbacks.

*Status:* the current code doesn't yet follow this design.  It still
builds transform output in the store and writes it after the parse,
and it keeps input ancestors only when a rule copies them to output.
The output sink and the input-only store are being added.


Dependency: ParrotDB
--------------------

Every persistent data structure in libpin lives inside a parrotdb
memory-mapped segment (``pa_mmap_t``).  Understanding the parrotdb
primitives is essential for reading the libpin source.

``pa_mmap_t``
    The base allocator.  Hands out 8 kB chunks backed by ``mmap(2)``,
    addressable by a 32-bit chunk number.  Supports persistence and sharing
    across processes.  Maximum segment size is 32 TB.

``pa_fixed_t``
    A paged array of fixed-size records, similar to a software page table.
    A 32-bit *atom* encodes a page number in the high bits and an index
    within that page in the low bits (the split controlled by a ``shift``
    parameter).  Supports up to 4G records of each type.
    ``pa_fixed_element`` forces a page to be allocated if not yet mapped,
    while ``pa_fixed_atom_addr`` returns NULL for an unmapped page.

``pa_arb_t``
    Arbitrary-sized allocation using a power-of-two allocator; used for
    text content that varies in length.

``pa_istr_t`` / ``pa_pat_t``
    Immutable interned strings indexed by a patricia tree.  Once a string
    is stored it cannot be freed individually, but every distinct string
    gets a unique atom number, making equality comparison a single integer
    compare.

``pa_bitmap_t``
    Paged bitmaps used by the rulebook to record which element names a rule
    applies to.

**Typed atoms.**  Raw ``pa_atom_t`` values (``uint32_t``) are wrapped in
single-field structs so the compiler enforces that, for example, a node
atom cannot be accidentally passed where a rule-state atom is expected.
The ``gen/`` subdirectory holds headers generated by ``bin/gen-code.sh``
that emit typed ``alloc``, ``free``, ``addr``, and ``element`` inline
functions for each atom type (e.g. ``pin_node_alloc``, ``pin_rstate_element``).


Source Components
-----------------

pin_source_t -- Tokeniser
~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_source.h``, ``pin_source.c``

``pin_source_t`` is a pull tokeniser that reads an XML file (or
memory buffer) and presents one token at a time to the caller.  It does
**not** build a tree; it just classifies byte ranges of the input.

The central API is::

    pin_node_type_t pin_source_next_token(pin_source_t *srcp,
                                        char **datap, char **restp);

The return value is one of the ``PIN_TYPE_*`` constants defined in
``pin_common.h``:

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Token type
     - Meaning
   * - ``PIN_TYPE_OPEN``
     - Opening element tag; ``*datap`` is the tag name, ``*restp`` is the
       unparsed attribute string.
   * - ``PIN_TYPE_CLOSE``
     - Closing tag; ``*datap`` is the tag name.
   * - ``PIN_TYPE_EMPTY``
     - Self-closing tag (``<foo/>``); same fields as OPEN.
   * - ``PIN_TYPE_TEXT``
     - Text content; ``*datap`` points to the start, ``*restp`` to the end
       (NUL termination is not always possible here).
   * - ``PIN_TYPE_UNESC``
     - Unescaped text (from a ``<![CDATA[...]]>`` section).
   * - ``PIN_TYPE_COMMENT``
     - XML comment.
   * - ``PIN_TYPE_PI``
     - Processing instruction.
   * - ``PIN_TYPE_ATSTR``
     - Attribute string (raw, unparsed).
   * - ``PIN_TYPE_ATTRIB``
     - A single parsed attribute name/value pair.
   * - ``PIN_TYPE_EOF``
     - End of input.

The tokeniser works by repeatedly calling ``memchr`` for the next ``<`` or
``>`` boundary rather than scanning byte-by-byte, which is the primary
source of its speed advantage.

Flags on ``pin_source_t`` (``XPSF_*``) control behaviour such as whitespace
trimming, ignoring comments, tracking line numbers, and whether the file
is memory-mapped or read into a heap buffer.

pin_workspace_t -- Storage Pools
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_workspace.h``, ``pin_workspace.c``

A workspace owns the parrotdb tables that back a document (or a group of
documents that share names).  Multiple trees can share a single workspace.

.. list-table::
   :header-rows: 1
   :widths: 25 55

   * - Field
     - Purpose
   * - ``xw_mmap``
     - Underlying ``pa_mmap_t`` segment.
   * - ``xw_nodes``
     - ``pa_fixed_t`` of ``pin_node_t`` records (the tree nodes).
   * - ``xw_names`` / ``xw_names_index``
     - Interned element and attribute names (``pa_istr_t`` + ``pa_pat_t``).
       Two nodes with the same name atom are guaranteed to have identical
       names; comparison is O(1).
   * - ``xw_ns_map`` / ``xw_ns_map_index``
     - Pool of ``pin_ns_map_t`` records mapping namespace prefixes to URIs.
       Namespace handling collapses identical prefix->URI pairs to a single
       atom.
   * - ``xw_textpool``
     - ``pa_arb_t`` for variable-length text content and attribute values.
   * - ``xw_nodeset_chunks`` / ``xw_nodeset_info``
     - Storage for node sets (see below).

pin_node_t and pin_tree_t -- The Tiny Tree
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_node.h``, ``pin_tree.h``, ``pin_tree.c``

The tree representation follows the *tiny tree* pattern: each node carries
only two child-related pointers, keeping the node footprint at 32 bytes.

``pin_node_t`` fields:

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Field
     - Meaning
   * - ``xn_type``
     - Node type (``PIN_TYPE_*``).
   * - ``xn_depth``
     - Depth in the hierarchy (origin 1; 0 reserved for the virtual root).
   * - ``xn_flags``
     - Attribute presence and extraction flags.
   * - ``xn_ns_map``
     - Raw atom for the namespace prefix->URI mapping for this node.
   * - ``xn_name``
     - Raw atom for the element/attribute name in the workspace name pool.
   * - ``xn_parent``
     - Atom of the parent node.
   * - ``xn_next``
     - Atom of the next sibling, **or** the parent if this node is the last
       sibling.  The depth field distinguishes these two cases during tree
       traversal.
   * - ``xn_contents``
     - Overloaded field: first-child atom for element nodes; text atom for
       text/attribute nodes; namespace-map atom for NS nodes.

The "last sibling points to parent" trick eliminates a separate parent
pointer from every node.  Tree traversal uses depth comparisons to tell
whether ``xn_next`` is a sibling or a parent link.

``pin_tree_t`` wraps a ``pin_tree_info_t`` (which lives in the mmap and holds
the root node atom and maximum depth) together with a pointer to its
workspace.

**Insertion stack.**  The ``pin_insert_t`` structure maintains a depth-indexed
stack of ``pin_istack_t`` frames, one per level of the open hierarchy.  Each
frame records the current node atom and pointer, the last child appended
(for O(1) sibling append), the active rule action, the current rulebook
state, and the original element name (used when a rule renames a tag via
``use-tag``).

pin_parse_t -- The Parser
~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_parse.h``, ``pin_parse.c``

``pin_parse_t`` ties together a source, a rulebook, and an insertion point.
Calling ``pin_parse(parsep)`` drives the tokeniser loop: for each token it
consults the rulebook, executes the resulting action, and either inserts a
node into the tree or discards it.

The parser has two ways of getting nodes out (see "Store and Output"
above for the design they are moving to):

* **Tree building** (default): nodes are inserted into the ``pin_insert_t``
  tree via ``pin_insert_open`` / ``pin_insert_node`` / ``pin_insert_close``.
* **Store walk**: ``pin_parse_emit(parsep, func, opaque)`` walks the
  tree as it stands and calls ``func`` for each node.
  ``pin_parse_emit_xml`` uses it to write the tree as XML.  This is a
  dump of the store, not a streaming path: everything it writes has
  been held in the store until the call.  Today transform output is
  written this way, after the parse.  Under the design above that
  output goes through the output sink as it is produced, and the store
  walk is used only for index mode and debugging.

The parser also holds a **default rule** (``xp_default_rule``) used when no
rulebook is present or when the rulebook has no matching rule and no
per-state default.  Out of the box this rule saves everything
(``PIA_SAVE``).

``pin_parse_set_default_rule`` lets the caller change the parser-level
default (e.g. to ``PIA_DISCARD`` for a "discard unless explicitly saved"
policy that complements state-specific rules).

pin_rulebook_t -- Rule-Driven Transformation
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_rules.h``, ``pin_rules.c``

A *rulebook* is a compiled set of states and rules that controls how
incoming elements are handled during parsing.  Rulebooks live in their own
``pa_mmap_t`` segment so they can be compiled once and memory-mapped into
multiple parser processes.

**States** (``pin_rstate_t``)
    A state is a named set of rules active while the parser is at a certain
    depth or context.  Each state has:

    * ``xrbs_first_rule`` -- head of the singly-linked list of explicit rules.
    * ``xrbs_default_rule`` -- fallback rule applied to any element not matched
      by an explicit rule.  If null the parser-level default applies.

    The initial state (``PIN_STATE_INITIAL``, id 1) is entered at parse start.
    States are direct-indexed by their integer id, so ``pin_rstate_element``
    (which forces page allocation) must be used rather than
    ``pin_rstate_addr`` (which returns NULL for unmapped pages) when a script
    uses non-sequential state ids.

**Rules** (``pin_rule_t``)
    Each rule carries:

    * ``xr_bitmap`` -- a ``pa_bitmap_t`` recording which element name atoms
      this rule matches.  ``XRF_MATCH_ALL`` makes it a wildcard.
    * ``xr_action`` -- what to do when the rule fires (see below).
    * ``xr_use_tag`` -- optional replacement name atom; if set, the inserted
      node gets this name instead of the original element name.
    * ``xr_new_state`` -- if non-null, the parser switches to this state for
      the matched element's children.
    * ``xr_next`` -- next rule in the state's list.

**Actions** (``pin_action_type_t``, ``PIA_*``)

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Action
     - Behaviour
   * - ``PIA_NONE``
     - No action; effectively a no-op placeholder.
   * - ``PIA_SAVE``
     - Insert the element (and its subtree) into the output tree.
   * - ``PIA_SAVE_ATSTR``
     - Save the element and preserve the raw unparsed attribute string.
   * - ``PIA_SAVE_ATTRIB``
     - Save the element with fully parsed name/value attribute nodes.
   * - ``PIA_EMIT``
     - Insert the element; equivalent to SAVE but semantically marks nodes
       intended for direct output rather than intermediate storage.
   * - ``PIA_DISCARD``
     - Push a *phantom frame* onto the insertion stack (no node allocated).
       All children, including nested elements, are silently dropped.  On the
       matching close tag the phantom frame is popped and parsing resumes
       normally.
   * - ``PIA_RETURN``
     - Force ``pin_parse()`` to return to the caller, enabling incremental or
       co-routine-style parsing.

**Rule matching.**  ``pin_rulebook_find`` walks the explicit rule list for the
current state, testing each rule's bitmap against the incoming element's name
atom.  On a miss it falls back to the state's ``xrbs_default_rule`` before
returning NULL (which causes the parser-level default to apply).

**Rulebook scripts.**  A rulebook is loaded from an XML script file.  The
format mirrors the internal data model directly::

    <script>
      <state id="1" action="save">
        <rule tag="one" action="emit"/>
        <rule tag="two" action="emit" new-state="2" use-tag="content"/>
        <rule tag="three" action="discard"/>
      </state>
      <state id="2" action="discard">
        <rule tag="name" action="emit"/>
        <rule tag="protocol" action="emit"/>
      </state>
    </script>

The ``action`` attribute on ``<state>`` sets the state's default rule.  The
``action`` attribute on ``<rule>`` sets the per-tag action.  ``new-state``
causes child elements to be matched against the named state.  ``use-tag``
renames the emitted element.

``pin_rulebook_setup`` parses a script file using a parser instance (the
rulebook compiler is itself built on libpin) and populates the rulebook's
``pa_mmap_t`` with the resulting state and rule arrays.

pin_nodeset_t -- Node Sets
~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_nodeset.h``

A node set is an ordered collection of node atom references, implemented as
a singly-linked list of fixed-size *chunks*.  Each chunk is a page of
``pa_atom_t`` values (default 256 per chunk, configurable).  An
``pin_nodeset_info_t`` record in the mmap holds the head and tail of the
chunk chain; a heap-side ``pin_nodeset_t`` wraps it with a workspace pointer.

Node sets support four semantic types (``PIN_NSTYPE_*``): normal, result-tree
fragment (RTF), normal variable, and mutable variable -- mirroring XSLT
concepts for future use in the XSLT replacement.

pin_xpath_t -- XPath (Early Stage)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_xpath.h``, ``pin_xpath.c``

The XPath subsystem is in an early design phase.  The header defines the
outline of a compiled XPath expression as a tree of ``pin_xpath_op_t`` nodes
(operations: name-test, node-type test, predicate, OR, AND, NOT) and an
evaluation context (``pin_xpath_context_t``) and result type
(``pin_xpath_result_t``).  No evaluation engine exists yet.

pin_whiffle -- Tree Traversal
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_whiffle.h``, ``pin_whiffle.c``

``pin_whiffle_test`` is a utility that exercises tree traversal ("whiffling"
through the tree in the sense of scanning forward through siblings and
descending into children).  It serves as a performance and correctness harness
for the tiny-tree layout.


Parsing Flow
------------

The following sequence describes a typical parse with a rulebook::

    pin_workspace_t *xwp = pin_workspace_open(pmap, "doc");
    pin_rulebook_t  *xrb = pin_rulebook_open("script.in");

    pin_parse_t *parsep = pin_parse_open(pmap, xwp, "doc",
                                       "input.xml", XPSF_IGNORE_WS);
    pin_parse_set_rulebook(parsep, xrb);

    pin_parse(parsep);           /* drives the tokeniser loop */

    pin_parse_emit_xml(parsep, stdout);  /* write the result */

    pin_parse_destroy(parsep);
    pin_rulebook_close(xrb);

Inside ``pin_parse``:

1. ``pin_source_next_token`` returns the next token type and data pointers.
2. For ``PIN_TYPE_OPEN`` / ``PIN_TYPE_EMPTY``, the element name is interned in
   the workspace name pool and ``pin_rulebook_find`` is called with the
   current stack-top state to locate a matching rule.
3. The rule action is dispatched:

   * ``PIA_SAVE`` / ``PIA_EMIT``: ``pin_insert_open`` allocates a new
     ``pin_node_t``, links it as a child of the current frame, and pushes a
     new frame.  If the rule specifies ``xr_new_state``, the new frame's
     ``xs_statep`` is set to the target state so child lookups use it.
   * ``PIA_DISCARD``: a phantom frame (``xs_node == NULL``,
     ``xs_action == PIA_DISCARD``) is pushed.  Subsequent calls to
     ``pin_insert_open`` and ``pin_insert_node`` detect this frame and return
     immediately without allocating.  Child elements inside a discard frame
     push additional phantom frames so that arbitrary nesting is handled
     correctly.
4. For ``PIN_TYPE_TEXT``, ``pin_insert_node`` allocates a text node in the
   text pool unless the current frame is a phantom discard frame.
5. For ``PIN_TYPE_CLOSE``, ``pin_insert_close`` pops the current frame.  If
   the frame is a phantom discard frame it is simply discarded; otherwise the
   parent frame's last-child hint is updated for O(1) sibling appends.

Code Generation
---------------

The ``gen/`` directory (produced by ``bin/gen-code.sh``) contains inline
function sets for each typed atom kind used in libpin:

* ``pin_rule_id_gen.h`` / ``pin_rstate_id_gen.h`` -- atom type declarations
  (wrapping ``pa_fixed_atom_t``).
* ``pin_rule_id_funcs_gen.h`` / ``pin_rstate_id_funcs_gen.h`` -- typed
  ``alloc``, ``free``, ``addr``, and ``element`` functions for rules and
  states inside a ``pin_rulebook_t``.
* ``pin_node_gen.h`` / ``pin_ns_map_gen.h`` -- same for nodes and namespace
  map entries inside a ``pin_workspace_t``.
* ``pin_nodeset_chunk_gen.h`` / ``pin_nodeset_info_gen.h`` -- for node set
  chunks and info records.

The ``element`` variant (e.g. ``pin_rstate_element``) calls
``pa_fixed_element``, which allocates the underlying page if it has not yet
been mapped.  This is required for direct-indexed access patterns (such as
rulebook state lookup by id) where pages may not have been allocated in
sequential order.
