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
  24 bytes per node versus ~200 bytes for a libxml2 node.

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
   * - ``NUS_TYPE_EMPTY``
     - Self-closing tag (``<foo/>``); same fields as OPEN.
   * - ``NUS_TYPE_CLOSE``
     - Closing tag; ``*datap`` is the tag name.
   * - ``NUS_TYPE_TEXT``
     - Text content; ``*datap`` points to the start, ``*restp`` to the end
       (NUL termination is not always possible here).
   * - ``NUS_TYPE_CDATA``
     - Text from a ``<![CDATA[...]]>`` section (same value as
       ``NUS_TYPE_UNESC``).
   * - ``NUS_TYPE_COMMENT``
     - XML comment.
   * - ``NUS_TYPE_PI``
     - Processing instruction.
   * - ``NUS_TYPE_DTD``
     - A ``<!DOCTYPE ...>`` declaration.
   * - ``NUS_TYPE_FAIL``
     - Malformed input.
   * - ``NUS_TYPE_EOF``
     - End of input.

The tokeniser works by repeatedly calling ``memchr`` for the next ``<`` or
``>`` boundary rather than scanning byte-by-byte, which is the primary
source of its speed advantage.

Flags on ``nus_source_t`` (``NPSF_*``) control behaviour such as whitespace
trimming, ignoring comments and DTDs, tracking line numbers, and whether
the file is memory-mapped or read into a heap buffer.  Input that a flag
ignores is skipped inside the call; the caller never sees it.

nus_workspace_t -- Storage Pools
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_workspace.h``, ``nus_workspace.c``

A workspace owns the parrotdb tables that back a document (or a group of
documents that share names).  Multiple trees can share a single workspace.
The rulebook uses the same workspace, so a compiled name and an input
name are the same atom.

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
   * - ``nw_srcfiles`` / ``nw_srcfiles_index``
     - Script file names, for the source locations in error messages.
   * - ``nw_textpool``
     - ``pa_arb_t`` for variable-length text content and attribute values.
   * - ``nw_nodeset_chunks`` / ``nw_nodeset_info``
     - Storage for node sets (see below).

nus_node_t and nus_tree_t -- The Tiny Tree
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_node.h``, ``nus_tree.h``, ``nus_tree.c``

The tree representation follows the *tiny tree* pattern: each node carries
one child link and one "next" link, and a node is 24 bytes.

``nus_node_t`` fields:

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Field
     - Meaning
   * - ``nn_type``
     - Node type (``NUS_TYPE_*``).  Attributes are ``NUS_TYPE_ATTRIB``
       (or ``NUS_TYPE_ATSTR`` for an unparsed attribute string) and
       namespaces ``NUS_TYPE_NS``.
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

Since the last sibling points back to its parent, a walk of the tree
follows ``nn_contents`` and ``nn_next`` alone, using depth comparisons
to tell whether ``nn_next`` went across or up.

``nus_tree_t`` wraps a ``nus_tree_info_t`` (which lives in the mmap and holds
the root node atom and maximum depth) together with a pointer to its
workspace.

nus_nodeset_t -- Node Sets
~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``nus_nodeset.h``

A node set is an ordered collection of node atom references, implemented as
a singly-linked list of fixed-size *chunks*.  Each chunk is a page of
``pa_atom_t`` values (default 256 per chunk, configurable).  An
``nus_nodeset_info_t`` record in the mmap holds the head and tail of the
chunk chain; a heap-side ``nus_nodeset_t`` wraps it with a workspace pointer.

Node sets have four types (``NUS_NSTYPE_*``): normal, result-tree
fragment (RTF), variable, and mutable variable.  The node-sets that
op execution makes as it runs are not these: they are heap arrays
in ``pin_exec_state_t`` (see ``pin_value.h``).

pin_parse_t -- The Parser
~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_parse.h``, ``pin_parse.c``, ``pin_insert.h``

``pin_parse_t`` ties together a source (``pp_srcp``), a rulebook
(``pp_rulebook``), the pattern filter (``pp_filter``), the insertion
point (``pp_insert``), the op engine's state (``pp_exec``) and the
output sinks (``pp_result``).  ``pin_parse(parsep)`` drives the
tokeniser loop: for each token it finds the rule, opens, drops or
passes the element, writes output, and runs whatever the rule runs.

Nodes go into the store, and output goes to the sinks (see "Store and
Output" and "Output" above).  ``pin_parse_emit(parsep, func, opaque)``
walks the store as it stands and calls ``func`` for each node;
``pin_parse_emit_xml()`` uses it to write the store as XML.  This is
for index mode, script rulebooks and debugging, not transform output.

The **default rule** (``pp_default_rule``) applies when no rule
matches.  It is ``PIA_SAVE`` out of the box;
``pin_parse_set_default_rule()`` changes it.  A rulebook compiled
from a stylesheet sets ``PIA_BUILTIN``, XSLT's built-in template:
the element's text passes through and its children are dispatched.

**Insertion stack.**  ``pin_insert_t`` holds two stacks of
``pin_istack_t`` frames:

* ``pin_stack``, one frame per open input element, so ``pin_depth``
  is the input depth.  A frame has the element's node (atom and
  pointer), the last child appended (for O(1) sibling append), the
  action, the rulebook state, the original name (for ``use-tag``),
  and the close ops it runs with the template rule they belong to.
  Other fields say what to keep: ``ps_context_retain`` keeps the
  subtree as the close ops' context, ``ps_hold`` keeps the element
  after it closes, ``ps_misc`` says which comments and PIs below it
  are kept, and the ``ps_sib_*`` and ``ps_late_*`` fields hold
  children back for a sibling-reading template or for late globals.
* ``pin_ostack``, one frame per open output element: a literal or
  copied element written to the output, with no node in the store.

The two nest strictly.  ``ps_emit`` says whether a frame's content
goes to the output (``PSE_CONTENT``) and whether the output has an
open element for it (``PSE_OPEN``).  ``pin_body`` is the body
instruction engine's frame stack (see below).

pin_rulebook_t -- Rules
~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_rules.h``, ``pin_rules.c``, ``nus_code.h``

A *rulebook* holds what controls a parse: rules, rule states, op
sequences, body instructions, the apply-templates index, the
per-mode filters, named templates, functions, keys, globals and the
output settings.  ``pin_rulebook_setup()`` opens its pools in the
workspace's ``pa_mmap_t``; ``pin_rulebook_close()`` frees it.  The
pool record layouts (``nus_rule_t``, ``nus_rstate_t``, ``nus_op_t``,
``nus_body_instr_t``, ``nus_apply_entry_t``) are in libnus's
``nus_code.h``; what their codes mean is in libpin.

A rulebook is filled in one of two ways:

* ``pin_compile()`` compiles a stylesheet (see below).  This is the
  normal use.
* ``pin_rulebook_prep()`` loads a *script*: an XML file of states and
  rules, parsed first by its own ``pin_parse_t``.  This is the early
  SAVE/EMIT/DISCARD model, kept for filtering without a stylesheet
  (tests/pin pin_03).

**Rules** (``nus_rule_t``).  One per template (or script rule):

* ``nr_bitmap`` -- the element name atoms a script rule matches;
  ``PRF_MATCH_ALL`` makes it a wildcard.
* ``nr_action`` -- the ``PIA_*`` action, when the rule runs no code.
* ``nr_mode``, ``nr_import_prec`` -- the template's mode and import
  precedence; a rule fires only in its own mode.
* ``nr_close_ops`` -- ops run when the element closes, over its
  retained subtree.
* ``nr_tree_ops`` -- the whole body as ops, run when an
  apply-templates in a retained subtree reaches the element.
* ``nr_body`` -- the first body instruction, for a body that streams.
* ``nr_reach`` and ``nr_misc`` -- what the body reads (``XO_REACH_*``)
  and which comments and PIs it needs, which decide what is kept.
* ``nr_flags`` -- ``PRF_STREAM_APPLY`` and ``PRF_STREAM_SELF`` mark
  a body that streams an apply-templates or a copy-of/value-of of
  ".", used when the whole stylesheet allows it;
  ``PRF_LATE_READ``/``PRF_LATE_SELF`` mark one that reads a late
  global (see "Store and Output").
* ``nr_use_tag``, ``nr_new_state`` -- for script rules: a new name
  for the element, and the state its children are matched in.

**States** (``nus_rstate_t``).  A state has a list of rules
(``nrs_first_rule``) and a default rule (``nrs_default_rule``).  The
initial state (``PIN_STATE_INITIAL``, id 1) is entered at parse start.
``pin_rulebook_find()`` walks the current state's rules, testing each
bitmap against the element's name atom, then tries the default rule;
NULL means the parser's default rule.  Only scripts make states and
rules in them; a compiled stylesheet's initial state is empty, and
its rules are reached by the filter.  States are direct-indexed by
id, so ``pin_rstate_element()`` (which forces page allocation) is used
rather than ``pin_rstate_addr()``.

**Actions** (``nus_action_type_t``, ``PIA_*``)

.. list-table::
   :header-rows: 1
   :widths: 20 60

   * - Action
     - Behaviour
   * - ``PIA_DISCARD``
     - The element is put in the store (so its descendants have their
       ancestors) but nothing below it is kept or written.
   * - ``PIA_SAVE``
     - Save the element and its subtree in the store.
   * - ``PIA_SAVE_ATSTR``
     - Save the element and its raw, unparsed attribute string.
   * - ``PIA_SAVE_ATTRIB``
     - Save the element with parsed name/value attribute nodes.
   * - ``PIA_EMIT``
     - As ``PIA_SAVE``.
   * - ``PIA_BUILTIN``
     - XSLT's built-in template: text passes through, children are
       dispatched.
   * - ``PIA_LITERAL``
     - Write an element named by ``nr_use_tag`` in place of the
       matched one, which is discarded.
   * - ``PIA_WRAP``
     - Wrap the matched element in one named by ``nr_use_tag``.
   * - ``PIA_NONE``, ``PIA_RETURN``, ``PIA_SAVE_ALL``
     - Not acted on.

A script looks like this (tests/pin/one.xs)::

    <script>
      <state id="1" action="discard">
        <rule tag="chassis-inventory" action="emit" use-tag="inventory"
              new-state="2"/>
      </state>
      <state id="2" action="discard">
        <rule tag="chassis" action="discard" new-state="3"/>
      </state>
      <state id="3" action="save">
        <rule tag="name" use-tag="identifier"/>
        <rule tag="serial-number" use-tag="sernum"/>
        <rule tag="description" action="discard"/>
      </state>
    </script>

``action`` on ``<state>`` sets the state's default rule; on ``<rule>``
it sets the rule's action.  ``new-state`` matches the element's
children against that state, and ``use-tag`` renames the element
(or names the literal or wrapper).  Only scripts make ``PIA_LITERAL``
and ``PIA_WRAP`` rules; a script can't set their optional text and
leading element (``nr_literal_text``, ``nr_pre_tag``).

pin_compile -- The Compiler
~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_compile.h``, ``pin_compile.c``

``pin_compile(docp, xfp, rb, action, import_prec)`` compiles a
stylesheet (an ``xmlDoc``, from XSLT or SLAX) into the rulebook
``rb`` and the default-mode filter ``xfp``.  Includes and imports are
compiled in, with lower import precedence for imports; a module
loader (``pin_rulebook_set_module_loader()``) reads SLAX modules.

For each ``xsl:template match=``, it allocates a rule and adds each
``|`` alternative of the pattern to the mode's filter, with the rule
id as the pattern's action, and to the apply-templates index
(``prb_apply_pat``, keyed by mode and name).  ``match="/"`` and
simple absolute patterns become ``prb_root_rule``.  A named template,
``func:function``, ``xsl:key``, global and output setting go into the
rulebook's own tables.

The rule: stream where we can, buffer where we must.  A body is
compiled to ops (``nr_close_ops``), which run at the element's close
over the retained subtree.  When the body's one reader of the input
is a for-each, apply-templates, copy-of or value-of that can stream,
it is also compiled to body instructions (``nr_body``), which run as
the input arrives and keep at most one item.  How far each body reads
(its reach) decides what the store keeps.

pin_filter -- Pattern Dispatch
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_filter.h``, ``pin_filter.c``

Match patterns are compiled into libxo's ``xo_filter_t``, a trie/FSM
walked as elements open and close.  ``pin_filter_create()`` gives it a
libnus data backend, so the trie's names are workspace atoms and a
name test is an integer compare.  The default mode's filter is
``pp_filter``; each other mode has one in the rulebook.

At each open, the filter's status picks the path:

* DEAD: no pattern can match below here.  The rulebook state may
  still have a rule; otherwise the element gets the built-in rule or
  is discarded.
* FULL: a pattern matched, and its action is the rule id.
* PRED: a predicate reads the element's content, so the element is
  kept and the winner is picked at its close, by applying templates
  to it (``prb_apply_self``).
* TRACK: a prefix of some pattern matched.  A bare-name template in
  the apply index still applies.

XPath expressions in bodies are compiled by libxo's evaluator
(``xo_eval``) into programs the op engine runs (``prb_eval_progs``).

pin_exec -- Op Execution
~~~~~~~~~~~~~~~~~~~~~~~~

*Files:* ``pin_exec.h``, ``pin_exec.c``, ``pin_value.h``,
``pin_sort.h``, ``pin_sort.c``

An op sequence is a list of ``nus_op_t`` (``PIN_OP_*``) linked by
``nop_next``, with ``nop_alt`` for branches.  ``pin_exec_run()`` runs
one against a context node in the store.  ``pin_exec_state_t`` keeps
the value stack (``pin_value_t``: node, node-set, string, number,
boolean), the op-sequence stack, variable bindings, and the node-sets
and strings made while running, freed when their scope ends.  Output
goes to the current destination: the sinks, or a fragment being
built for a variable.  Sorting (``xsl:sort``) uses ``pin_stree_t``,
a patricia tree of sort keys.

Body Instructions
~~~~~~~~~~~~~~~~~

*Files:* ``pin_body.h``, ``pin_parse.c``

A streaming body is a list of ``nus_body_instr_t`` (``BIA_*``): static
output (``BIA_EMIT_OPEN``, ``BIA_EMIT_TEXT``, ...), ``BIA_IF`` and
jumps, and one streaming instruction that pauses the body while the
input arrives:

* ``BIA_FOR_EACH`` -- each item of the select is kept until it
  closes, then the loop body runs on it as ops and it is freed.
* ``BIA_APPLY`` -- the children are dispatched as they arrive.
* ``BIA_COPY_OF``, ``BIA_VALUE_SELF`` -- the element is copied or its
  text written as it arrives.

The body resumes when the matched element closes.  Its frames
(``pin_body_frame_t``) are on ``pin_insert_t``'s ``pin_body`` stack.


Parsing Flow
------------

A stylesheet run, as ``slaxproc --stream`` does it::

    pa_mmap_t *pmp = pa_mmap_open(NULL, "app", 0, 0644);
    nus_workspace_t *nwp = nus_workspace_open(pmp, "app");

    xo_filter_t *xfp = pin_filter_create(NULL, nwp);
    pin_rulebook_t *rb = pin_rulebook_setup(nwp, NULL, "app");
    pin_compile(docp, xfp, rb, PIA_DISCARD, 0);

    pin_parse_t *parsep = pin_parse_open(pmp, nwp, "app", "input.xml", 0);
    pin_parse_set_filter(parsep, xfp);
    pin_parse_set_rulebook(parsep, rb);

    nus_output_stream_t stream;
    nus_output_stream_file_init(&stream, stdout);
    pin_parse_add_output_method(parsep, NULL, &stream, 0);

    pin_parse(parsep);           /* output is written as it is made */

    pin_parse_destroy(parsep);
    pin_filter_destroy(xfp);
    pin_rulebook_close(rb);
    nus_workspace_close(nwp);
    pa_mmap_close(pmp);

With a compiled stylesheet and no sink attached, ``pin_parse()``
writes to stdout.  A script
rulebook (tests/pin/pin_03.c) parses the script with its own parser,
calls ``pin_rulebook_prep()`` on it, sets the rulebook on a second
parser, and writes the store with ``pin_parse_emit_xml()`` after the
parse.

Inside ``pin_parse``, for each token:

1. ``nus_source_next_token()`` returns the token type and data
   pointers.
2. For ``NUS_TYPE_OPEN`` / ``NUS_TYPE_EMPTY``, the name is interned,
   the filter takes a step, and the rule is found as "pin_filter"
   describes.  An element held back for late globals or a sibling
   reader is kept and dispatched later.
3. ``pin_parse_handle_rule()`` acts on the rule.  With close ops, the
   element is saved and its frame keeps the subtree as context.
   With a body, the body runs, up to its streaming instruction.
   Otherwise the action decides: the element is saved, discarded, or
   passed through (``PIA_BUILTIN``).
4. Text goes to the store if the frame keeps it, and to the output if
   its content is output.
5. For ``NUS_TYPE_CLOSE``, ``pin_insert_close()`` pops the frame:
   close ops run over the retained subtree, a paused body resumes,
   and the element, with anything below it that nothing still needs,
   is freed.

Code Generation
---------------

The ``gen/`` directories of libnus and libpin (produced by
``bin/gen-code.sh`` in the build tree) contain inline function sets
for each typed atom kind.  The ``nus_*_gen.h`` files are in libnus;
the ``pin_*_funcs_gen.h`` files, which work on a rulebook, are in
libpin:

* ``nus_rule_id_gen.h``, ``nus_rstate_id_gen.h``, ``nus_op_id_gen.h``,
  ``nus_body_instr_id_gen.h``, ``nus_apply_id_gen.h`` -- atom type
  declarations (wrapping ``pa_fixed_atom_t``).
* ``pin_rule_id_funcs_gen.h``, ``pin_rstate_id_funcs_gen.h``,
  ``pin_op_id_funcs_gen.h``, ``pin_body_instr_id_funcs_gen.h``,
  ``pin_apply_id_funcs_gen.h`` -- typed ``alloc``, ``free``, ``addr``,
  and ``element`` functions for those records inside a
  ``pin_rulebook_t``.
* ``nus_node_gen.h``, ``nus_ns_map_gen.h``, ``nus_srcfile_gen.h`` --
  the same for nodes, namespace map entries and source files inside a
  ``nus_workspace_t``.
* ``nus_nodeset_chunk_gen.h``, ``nus_nodeset_info_gen.h`` -- for node
  set chunks and info records.

The ``element`` variant (e.g. ``pin_rstate_element``) calls
``pa_fixed_element``, which allocates the underlying page if it has not yet
been mapped.  This is required for direct-indexed access patterns (such as
rulebook state lookup by id) where pages may not have been allocated in
sequential order.
