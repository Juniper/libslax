Compiling YANG with yangc
=========================

yangc compiles YANG (or YIN) modules into a schema database, a single
file that other tools open read-only.  The same program then checks
NETCONF data against that database and applies edit-config requests.

Use it to:

- check that a YANG module is correct, with file and line numbers;
- see a module's tree, or convert it between YANG and YIN;
- check a configuration, rpc or notification before it is sent to a
  device, or a device's reply after;
- test what an edit-config would do, without touching the device.

For how it works inside, see ``yangc-internals.rst``.

Quick start
-----------

Given ``example-if.yang``::

    module example-if {
      yang-version 1.1;
      namespace "urn:example:if";
      prefix ex;

      container interfaces {
        list interface {
          key name;
          leaf name { type string; }
          leaf mtu { type uint16 { range "68..9000"; } default 1500; }
          leaf enabled { type boolean; default true; }
          leaf speed { type uint32; must ". >= 10"; }
        }
      }
    }

Compile it.  No output means no problems::

    % yangc -o example-if.ydb example-if.yang

Look at it::

    % yangc --tree example-if.yang
    module: example-if
      +--rw interfaces
         +--rw interface* [name]
            +--rw name  string
            +--rw mtu?  uint16
            +--rw enabled?  boolean
            +--rw speed?  uint32

Check some data against it::

    % yangc validate -s example-if.ydb bad.xml
    bad.xml:3: error: /example-if:interfaces/interface[name='ge-0']/mtu: value 50 does not satisfy '68..9000' [invalid-value]
    bad.xml:4: error: /example-if:interfaces/interface[name='ge-1']/bogus: unknown element [unknown-element]
    bad.xml:3: error: /example-if:interfaces/interface[name='ge-0']/speed: must condition '. >= 10' not satisfied [operation-failed, must-violation]

The exit status is 0 if all is well and 1 if there were errors, so
yangc can be used in scripts and build rules.

Usage
-----

::

    yangc [-p dir]... [-F module:feat,...]... [-i module]...
          [-o schema.ydb] file...

Each file is a module or submodule.  Modules it imports are found on
the search path.

Options
-------

``-p dir``
    Add a directory to the module search path.  Directories are tried
    in order: ``-p``, then ``$YANG_MODPATH``, then the directories of
    the named files, then the installed standard modules.  Names are
    ``name.yang``, ``name@YYYY-MM-DD.yang`` and the same with ``.yin``.

``-i module``
    Mark a module as implemented.  Files named on the command line are
    implemented; others are only imported.

``-F module:feat,...``
    Enable the named features of a module.  Without ``-F`` for a
    module, all its features are on; ``-F module:`` turns them all
    off.

``-o file.ydb``
    Write the schema database.  It is written only if the compile
    has no errors.

``--ietf-order``
    Treat out-of-order statements as errors instead of warnings.

``--strict-xpath``
    Accept only XPath 1.0 in ``must`` and ``when``; the SLAX forms
    of operators are errors.

``-W id``, ``-W no-id``, ``-W error``
    Make a warning an error, silence a warning, or make all warnings
    errors.  ``id`` is a message id from ``--msg-ids``.

``--max-errors n``
    Print at most n errors per file.

``--msg-ids``
    Append ``[id]`` to each message.

Compiling
---------

Imported modules are found on the search path, so name only the
modules you want::

    % yangc -p yang/ietf -o router.ydb router.yang

Several modules, with one only imported and a feature turned off::

    % yangc -p yang -i ietf-interfaces -F router:bgp -o all.ydb \
          router.yang router-bgp.yang

Warnings do not stop the compile.  To make a build fail on them, or to
accept one you know about::

    % yangc -W error -W no-stmt-order -o router.ydb router.yang

Find the id to use with ``--msg-ids``; it is shown in brackets::

    % yangc --msg-ids broken.yang
    broken.yang:1:1: error: expected 'module' or 'submodule', not 'leaf' [error]

Inspection
----------

``--tree``, ``--tree-detail``
    Print the schema tree.

``--dump-stmts``, ``--dump-xpath``
    Print the parsed statements or the parsed XPath expressions.

``--yang``, ``--yin``
    Print each module in the named syntax.

``--dump-modules``, ``--dump-defs``, ``--dump-types``, ``--dump-finish``
    Print the loaded modules, definitions, types or the finished
    schema (for debugging).

``--check-values file``
    Check the values in a file against the types of the compiled
    modules (for testing).

``--parse-only``
    Parse the files but do not build a schema.

``--dump-db file.ydb``
    Open a database read-only and print a summary: modules, the
    data, rpc and notification trees, identities and features.  A
    file that is damaged, incomplete or from another version is
    refused with a message and exit status 1.

Examples::

    % yangc --yin router.yang > router.yin     # YANG to YIN
    % yangc --yang router.yin                  # and back
    % yangc --tree-detail router.yang          # add types, defaults, keys
    % yangc --dump-db router.ydb               # what was stored

Validation
----------

::

    yangc validate -s schema.ydb [options] file.xml ...

checks XML data against a schema database, printing one line per
error or warning.  The exit status is 1 if any file has errors.

``--class config|data|edit|yang-data|structure|rpc|reply|notification``
    What the file holds (default ``config``).  ``config`` and
    ``data`` expect the top element to hold the top-level nodes.
    ``yang-data`` and ``structure`` expect the top element to hold
    one instance of a ``rc:yang-data`` container or ``sx:structure``;
    key, unique, leafref, default, must and when are checked as for
    data.  The yang-data name is not part of the instance or of
    absolute paths.
    ``edit`` is ``config`` with the edit-config rules (``nc:operation``
    and ``yang:insert`` attributes).  ``rpc`` is a NETCONF ``<rpc>``
    request, including ``yang:action`` (``must`` and ``when`` see the
    enclosing data; with ``--running`` the list entry must exist);
    ``reply`` is an
    ``<rpc-reply>``; ``notification`` is a ``<notification>``.

``--rules full|partial``
    ``full`` (the default) adds the checks that need the whole
    document: mandatory, min/max-elements, when, must, leafref,
    instance-identifier and unique.  ``partial`` checks structure and
    values only.

``--running file``
    The running datastore, which must and leafref in an ``rpc`` may
    refer to.

``--request file``
    The ``<rpc>`` that a ``reply`` answers.

``--format text|xml|json``
    Error format: one-line text (the default), NETCONF
    ``<rpc-error>`` elements, or RFC 8040 JSON.

``--defaults``
    If the data is valid, print the document with defaults and
    non-presence containers added.

``--strict-order``
    List keys out of schema order are errors, not warnings.

``--check-anydata``
    Check the content of ``anydata``: each element must be a data node
    of a loaded module.  Keys and mandatory nodes are not required.
    Without it, ``anydata`` and ``anyxml`` content is not checked.

``--strict-filter``
    Elements of a ``get`` or ``get-config`` subtree filter that name
    no schema node are errors.  Without it they select nothing, as
    RFC 6241 describes.  Filter structure is always checked: text in
    a containment node, child elements in a leaf, an xpath filter
    without ``select`` (or one that does not parse), or ``select`` on
    a subtree filter.

``--input xml|nus``
    Where the data is held while it is checked.  ``nus`` reads it
    into a libnus workspace; results are the same.  ``edit`` accepts
    only ``xml``.  Comments and processing instructions are dropped
    when the data is read into libnus; they never affect validation.

``--show-types``
    If the data is valid, print each leaf's path and the data type
    it was tagged with (string, int64, uint64, double or boolean).
    For testing.

The checks follow RFC 7950 section 15 and the error tags of RFC 6241
Appendix A.  Data is never modified, except by ``--defaults``.

Examples:

Check a candidate configuration before loading it::

    % yangc validate -s router.ydb candidate.xml

Check only structure and values, for a fragment that is not a whole
configuration::

    % yangc validate -s router.ydb --rules partial fragment.xml

Give errors as NETCONF ``<rpc-error>`` elements or as RFC 8040 JSON,
for a tool that reads them::

    % yangc validate -s router.ydb --format json candidate.xml

Fill in the defaults::

    % yangc validate -s router.ydb --defaults good.xml
    <config>
      <interfaces xmlns="urn:example:if">
        <interface><name>ge-0</name><mtu>9000</mtu><enabled>true</enabled></interface>
      </interfaces>
    </config>


Applying edits
--------------

::

    yangc edit -s schema.ydb --running run.xml [options] request.xml

applies an edit-config to a copy of the running datastore and prints
the new datastore, or the errors.  ``request.xml`` is an ``<rpc>``
holding an ``<edit-config>``, an ``<edit-config>`` or a bare
``<config>``.  The request is first checked with the edit rules.
Operations follow RFC 6241 7.2: merge, replace, create, delete and
remove, with ``default-operation``; ``yang:insert`` positions entries
of ordered-by user lists; a new node replaces data in other cases of
its choice.

Errors found while applying are ``data-exists`` (create) and
``data-missing`` (delete), and ``bad-attribute`` with app-tag
``missing-instance`` for an insert that names a missing entry.  The
result is then checked as a full datastore.  Nodes that the edit did
not touch and whose ``when`` has become false are deleted; a node the
edit touched whose ``when`` is false is an error.

``--default-operation merge|replace|none``
    Used if the request has no ``default-operation``.

``--test-option test-then-set|set|test-only``
    Used if the request has no ``test-option``.  With
    ``test-then-set`` the new datastore is printed only if there are
    no errors; ``set`` skips the final check; ``test-only`` prints
    ``ok (not applied)`` and never the datastore.

``--error-option stop-on-error|continue-on-error|rollback-on-error``
    Used if the request has no ``error-option``.  ``stop-on-error``
    stops applying at the first error; ``continue-on-error`` reports
    every error; ``rollback-on-error`` prints nothing if there is
    any error.

``--format text|xml|json``
    Error format, as for ``validate``.

Example.  ``edit.xml`` merges a new MTU into ``ge-0`` and creates
``ge-9``::

    <edit-config xmlns="urn:ietf:params:xml:ns:netconf:base:1.0">
      <target><running/></target>
      <config>
        <interfaces xmlns="urn:example:if">
          <interface><name>ge-0</name><mtu>1400</mtu></interface>
          <interface xmlns:nc="urn:ietf:params:xml:ns:netconf:base:1.0"
                     nc:operation="create"><name>ge-9</name></interface>
        </interfaces>
      </config>
    </edit-config>

::

    % yangc edit -s example-if.ydb --running good.xml edit.xml
    <config>
      <interfaces xmlns="urn:example:if">
        <interface><name>ge-0</name><mtu>1400</mtu></interface>
        <interface><name>ge-9</name></interface>
      </interfaces>
    </config>

To see only whether it would work::

    % yangc edit -s example-if.ydb --running good.xml \
          --test-option test-only edit.xml
    ok (not applied)

Nothing is written to ``good.xml``; redirect the output to keep the
result.

Limits
------

- ``mandatory`` is not checked for edit payloads.
- In ``edit``, ``delete`` and ``remove`` ignore the children of the
  node, and the ``yang:key`` of ``insert`` accepts only
  ``[name='value']`` predicates.
- With ``rollback-on-error`` or ``test-then-set`` the edit is applied
  to a copy that is simply discarded; nothing is undone.
- ``id()`` always returns the empty node-set, and ``lang()`` is always
  false, since data attributes are not visible to XPath.

Message ids
-----------

======================  ==========================================
Id                      Meaning
======================  ==========================================
``error``               Errors with no specific id
``warning``             Warnings with no specific id
``stmt-order``          Statement out of order within its parent
``bad-escape``          Invalid backslash escape in a string
``feature-select``      ``-F`` names an unknown module or feature
``duplicate-module``    Same module and revision found twice
``revision-name``       File name revision differs from the newest
``orphan-submodule``    Submodule not included by a loaded module
``xml``                 Problem reading a YIN file
======================  ==========================================
