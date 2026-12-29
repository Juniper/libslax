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

libpin depends on parrotdb for all persistent storage.


Libraries
---------

The code is split into two libraries:

libnus (``libnus/nus_*.[ch]``, ``nus_`` / ``NUS_`` names)
    The data: the workspace (names, namespaces, text), nodes and
    trees, node-sets, navigation, the input tokeniser, the output
    event API with its XML and store sinks, and the
    layout of compiled code (rules, states, ops, body instructions)
    in parrotdb pools.  It links only parrotdb, libpsu and libxo.

libpin (``libpin/pin_*.[ch]``, ``pin_`` / ``PIN_`` names)
    The engine: the compiler, the rulebook, the streaming parse and
    dispatch, op execution, the libxo backend, sorting, and the
    extension function API (``pin_dyn.h``, with its libxml2 bridge).
    It links libnus.

The rule for the line: libpin uses libnus; libnus never names
libpin.  No libnus file includes a libpin header or uses a
``pin_`` symbol, and libnus.la links with ``-no-undefined``.  When
libnus must call up (an output sink, an error report), it calls a
function pointer the caller gave it.  libnus stores the engine's
numbers (op codes, ``PIA_*`` actions) but doesn't interpret them.
``bin/check-layering.sh`` checks the rule.

Struct fields in libnus use an ``n`` prefix (``nn_`` for
``nus_node_t``, ``nw_`` for ``nus_workspace_t``, ``nr_`` for
``nus_rule_t``, ...).  Engine structs keep their ``p`` prefixes
(``pp_``, ``ps_``, ...).


Store and Output
----------------

The libpin store (the tiny tree of ``nus_node_t`` in the parrotdb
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
* **Comments and PIs are kept only where an expression reads them.**
  ``count(comment())`` keeps the context element's own comments, not
  those of its children; ``.//comment()`` and ``copy-of`` keep the
  whole subtree's, also for nodes in a global's value.  A streamed
  copy writes them without storing them.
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
* **A global that reads the input** (``$g = /top/a/config/x``) is
  built when that input is complete, and only that input is kept
  until then.  A global that reads only the root element's name or
  attributes is built when the root opens.  A global that needs only
  the path's first match (``string(/top/config/x)``,
  ``boolean(...)``, ``(/top/config/x)[1]``, with no predicates) is
  built when that match closes.  Otherwise the whole input is kept
  and the global is built at the end, since another ``config`` could
  still follow.  slaxproc ``--globals-once``
  (``pin_rulebook_set_globals_once()``) says each element above the
  path's last step (``top``, ``a``) occurs once, so the global is
  built when ``a`` closes.  Until then, input outside that path waits
  in the store, and is processed once the global is built.  An
  element on the path that opens after that is a run-time error.  A
  ``*`` step (``/*/a/config/x``) is placed like a name: under
  ``--globals-once``, one element there is on the path.  Globals on
  different paths (``/top/a/x``, ``/top/b/y``) are built apart, each
  when its own input is complete, and input waits only for the
  globals its templates read.  A global that reads others is built
  once they are.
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


Output
------

Output passes down through layers.  Each upper layer is a sink, so
any of them can sit under the writer::

    writer ........... keeps the events well formed
      +-- store ...... events -> a fragment (variable bodies)
      +-- selector ... picks the method, then passes events on
            +-- method ... events -> bytes ("xml", "text", "json")
                  +-- stream ... bytes -> FILE, memory, callback

* **Stream** (``nus_output_stream_t``): ``write``, ``flush``,
  ``close`` and ``free`` callbacks.  Built-ins write to a ``FILE``
  (``nus_output_stream_file_init()``) or to memory
  (``nus_output_stream_buf_init()``, read with
  ``nus_output_stream_buf_data()``).  The caller owns a stream; a
  sink writes to it but never closes or frees it.
* **Method** (``nus_output_method_t``): a name and an init function
  that makes the sink.  The built-ins are "xml", "text" and "json".
  ``nus_output_method_register()`` adds one, and hides a built-in of
  the same name; register before any parse.
* **Selector** (``pin_output_select_init()``, attached by
  ``pin_parse_add_output_method()``): the method is the caller's name
  if given (slaxproc ``--json`` passes "json"), else the stylesheet's
  ``slax:make``, else its ``method``, else "xml".  An unknown name is
  an error.  "html" warns and uses "xml".  Indent: the caller's flag
  (slaxproc ``--indent``), else ``indent=``, else the method's default
  (on for "xml", off for "json").
* More than one selector can be attached; each gets every event.
* With a compiled stylesheet and no sink attached, ``pin_parse()``
  attaches a selector writing to stdout.  ``PIN_PF_STORE``
  (``pin_parse_flags_set()``) turns that off, leaving the store as
  the result: the input the stylesheet kept, not its output.  It
  keeps and frees input as it would with a sink.  A rulebook
  without a stylesheet never gets a default sink.

"xml" and "text" write as the events arrive.  "json" keeps the whole
result in a store fragment and writes it at the end, since a later
sibling with the same name turns a member into an array.  Its output
matches libslax's JSON writer (``slaxproc --run``).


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
functions for each atom type (e.g. ``nus_node_alloc``, ``pin_rstate_element``).


Source Components
-----------------

nus_source_t -- Tokeniser
~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_source.h``, ``nus_source.c``

``nus_source_t`` is a pull tokeniser that reads an XML file (or
memory buffer) and presents one token at a time to the caller.  It does
**not** build a tree; it just classifies byte ranges of the input.

The central API is::

    nus_node_type_t nus_source_next_token(nus_source_t *srcp,
                                        char **datap, char **restp);

The return value is one of the ``NUS_TYPE_*`` constants defined in
``nus_common.h``:

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Token type
     - Meaning
   * - ``NUS_TYPE_OPEN``
     - Opening element tag; ``*datap`` is the tag name, ``*restp`` is the
       unparsed attribute string.
   * - ``NUS_TYPE_CLOSE``
     - Closing tag; ``*datap`` is the tag name.
   * - ``NUS_TYPE_EMPTY``
     - Self-closing tag (``<foo/>``); same fields as OPEN.
   * - ``NUS_TYPE_TEXT``
     - Text content; ``*datap`` points to the start, ``*restp`` to the end
       (NUL termination is not always possible here).
   * - ``NUS_TYPE_UNESC``
     - Unescaped text (from a ``<![CDATA[...]]>`` section).
   * - ``NUS_TYPE_COMMENT``
     - XML comment.
   * - ``NUS_TYPE_PI``
     - Processing instruction.
   * - ``NUS_TYPE_ATSTR``
     - Attribute string (raw, unparsed).
   * - ``NUS_TYPE_ATTRIB``
     - A single parsed attribute name/value pair.
   * - ``NUS_TYPE_EOF``
     - End of input.

The tokeniser works by repeatedly calling ``memchr`` for the next ``<`` or
``>`` boundary rather than scanning byte-by-byte, which is the primary
source of its speed advantage.

Flags on ``nus_source_t`` (``NPSF_*``) control behaviour such as whitespace
trimming, ignoring comments, tracking line numbers, and whether the file
is memory-mapped or read into a heap buffer.

nus_workspace_t -- Storage Pools
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_workspace.h``, ``nus_workspace.c``

A workspace owns the parrotdb tables that back a document (or a group of
documents that share names).  Multiple trees can share a single workspace.

.. list-table::
   :header-rows: 1
   :widths: 25 55

   * - Field
     - Purpose
   * - ``nw_mmap``
     - Underlying ``pa_mmap_t`` segment.
   * - ``nw_nodes``
     - ``pa_fixed_t`` of ``nus_node_t`` records (the tree nodes).
   * - ``nw_names`` / ``nw_names_index``
     - Interned element and attribute names (``pa_istr_t`` + ``pa_pat_t``).
       Two nodes with the same name atom are guaranteed to have identical
       names; comparison is O(1).
   * - ``nw_ns_map`` / ``nw_ns_map_index``
     - Pool of ``nus_ns_map_t`` records mapping namespace prefixes to URIs.
       Namespace handling collapses identical prefix->URI pairs to a single
       atom.
   * - ``nw_textpool``
     - ``pa_arb_t`` for variable-length text content and attribute values.
   * - ``nw_nodeset_chunks`` / ``nw_nodeset_info``
     - Storage for node sets (see below).

nus_node_t and nus_tree_t -- The Tiny Tree
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_node.h``, ``nus_tree.h``, ``nus_tree.c``

The tree representation follows the *tiny tree* pattern: each node carries
only two child-related pointers, keeping the node footprint at 32 bytes.

``nus_node_t`` fields:

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Field
     - Meaning
   * - ``nn_type``
     - Node type (``NUS_TYPE_*``).
   * - ``nn_depth``
     - Depth in the hierarchy (origin 1; 0 reserved for the virtual root).
   * - ``nn_flags``
     - Attribute presence and extraction flags.
   * - ``nn_ns_map``
     - Raw atom for the namespace prefix->URI mapping for this node.
   * - ``nn_name``
     - Raw atom for the element/attribute name in the workspace name pool.
   * - ``nn_parent``
     - Atom of the parent node.
   * - ``nn_next``
     - Atom of the next sibling, **or** the parent if this node is the last
       sibling.  The depth field distinguishes these two cases during tree
       traversal.
   * - ``nn_contents``
     - Overloaded field: first-child atom for element nodes; text atom for
       text/attribute nodes; namespace-map atom for NS nodes.

The "last sibling points to parent" trick eliminates a separate parent
pointer from every node.  Tree traversal uses depth comparisons to tell
whether ``nn_next`` is a sibling or a parent link.

``nus_tree_t`` wraps a ``nus_tree_info_t`` (which lives in the mmap and holds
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

The parser also holds a **default rule** (``pp_default_rule``) used when no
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

**States** (``nus_rstate_t``)
    A state is a named set of rules active while the parser is at a certain
    depth or context.  Each state has:

    * ``nrs_first_rule`` -- head of the singly-linked list of explicit rules.
    * ``nrs_default_rule`` -- fallback rule applied to any element not matched
      by an explicit rule.  If null the parser-level default applies.

    The initial state (``PIN_STATE_INITIAL``, id 1) is entered at parse start.
    States are direct-indexed by their integer id, so ``pin_rstate_element``
    (which forces page allocation) must be used rather than
    ``pin_rstate_addr`` (which returns NULL for unmapped pages) when a script
    uses non-sequential state ids.

**Rules** (``nus_rule_t``)
    Each rule carries:

    * ``nr_bitmap`` -- a ``pa_bitmap_t`` recording which element name atoms
      this rule matches.  ``PRF_MATCH_ALL`` makes it a wildcard.
    * ``nr_action`` -- what to do when the rule fires (see below).
    * ``nr_use_tag`` -- optional replacement name atom; if set, the inserted
      node gets this name instead of the original element name.
    * ``nr_new_state`` -- if non-null, the parser switches to this state for
      the matched element's children.
    * ``nr_next`` -- next rule in the state's list.

**Actions** (``nus_action_type_t``, ``PIA_*``)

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
atom.  On a miss it falls back to the state's ``nrs_default_rule`` before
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

nus_nodeset_t -- Node Sets
~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_nodeset.h``

A node set is an ordered collection of node atom references, implemented as
a singly-linked list of fixed-size *chunks*.  Each chunk is a page of
``pa_atom_t`` values (default 256 per chunk, configurable).  An
``nus_nodeset_info_t`` record in the mmap holds the head and tail of the
chunk chain; a heap-side ``nus_nodeset_t`` wraps it with a workspace pointer.

Node sets support four semantic types (``NUS_NSTYPE_*``): normal, result-tree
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

    nus_workspace_t *nwp = nus_workspace_open(pmap, "doc");
    pin_rulebook_t  *prb = pin_rulebook_open("script.in");

    pin_parse_t *parsep = pin_parse_open(pmap, nwp, "doc",
                                       "input.xml", NPSF_IGNORE_WS);
    pin_parse_set_rulebook(parsep, prb);

    pin_parse(parsep);           /* drives the tokeniser loop */

    pin_parse_emit_xml(parsep, stdout);  /* write the result */

    pin_parse_destroy(parsep);
    pin_rulebook_close(prb);

This rulebook has no stylesheet, so the store is the result.  With
one from ``pin_compile()``, output goes to the attached sinks, or to
stdout if there are none.

Inside ``pin_parse``:

1. ``nus_source_next_token`` returns the next token type and data pointers.
2. For ``NUS_TYPE_OPEN`` / ``NUS_TYPE_EMPTY``, the element name is interned in
   the workspace name pool and ``pin_rulebook_find`` is called with the
   current stack-top state to locate a matching rule.
3. The rule action is dispatched:

   * ``PIA_SAVE`` / ``PIA_EMIT``: ``pin_insert_open`` allocates a new
     ``nus_node_t``, links it as a child of the current frame, and pushes a
     new frame.  If the rule specifies ``nr_new_state``, the new frame's
     ``ps_statep`` is set to the target state so child lookups use it.
   * ``PIA_DISCARD``: a phantom frame (``ps_node == NULL``,
     ``ps_action == PIA_DISCARD``) is pushed.  Subsequent calls to
     ``pin_insert_open`` and ``pin_insert_node`` detect this frame and return
     immediately without allocating.  Child elements inside a discard frame
     push additional phantom frames so that arbitrary nesting is handled
     correctly.
4. For ``NUS_TYPE_TEXT``, ``pin_insert_node`` allocates a text node in the
   text pool unless the current frame is a phantom discard frame.
5. For ``NUS_TYPE_CLOSE``, ``pin_insert_close`` pops the current frame.  If
   the frame is a phantom discard frame it is simply discarded; otherwise the
   parent frame's last-child hint is updated for O(1) sibling appends.

Code Generation
---------------

The ``gen/`` directories of libnus and libpin (produced by
``bin/gen-code.sh``) contain inline function sets for each typed atom
kind.  The ``nus_*_gen.h`` files are in libnus; the
``pin_*_funcs_gen.h`` files, which work on a rulebook, are in libpin:

* ``nus_rule_id_gen.h`` / ``nus_rstate_id_gen.h`` -- atom type declarations
  (wrapping ``pa_fixed_atom_t``).
* ``pin_rule_id_funcs_gen.h`` / ``pin_rstate_id_funcs_gen.h`` -- typed
  ``alloc``, ``free``, ``addr``, and ``element`` functions for rules and
  states inside a ``pin_rulebook_t``.
* ``nus_node_gen.h`` / ``nus_ns_map_gen.h`` -- same for nodes and namespace
  map entries inside a ``nus_workspace_t``.
* ``nus_nodeset_chunk_gen.h`` / ``nus_nodeset_info_gen.h`` -- for node set
  chunks and info records.

The ``element`` variant (e.g. ``pin_rstate_element``) calls
``pa_fixed_element``, which allocates the underlying page if it has not yet
been mapped.  This is required for direct-indexed access patterns (such as
rulebook state lookup by id) where pages may not have been allocated in
sequential order.
