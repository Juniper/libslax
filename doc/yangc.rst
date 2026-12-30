Compiling YANG with yangc
=========================

yangc compiles YANG (or YIN) modules into a schema database, a single
file that other tools open read-only.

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

Validation
----------

::

    yangc validate -s schema.ydb [options] file.xml ...

checks XML data against a schema database, printing one line per
error or warning.  The exit status is 1 if any file has errors.

``--class config|data|edit|rpc|reply|notification``
    What the file holds (default ``config``).  ``config`` and
    ``data`` expect the top element to hold the top-level nodes.
    ``edit`` is ``config`` with the edit-config rules (``nc:operation``
    and ``yang:insert`` attributes).  ``rpc`` is a NETCONF ``<rpc>``
    request, including ``yang:action``; ``reply`` is an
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

Limits
------

- ``anydata`` and ``anyxml`` content is not checked.
- Subtree filters in ``get`` and ``get-config`` are not checked; only
  the ``select`` of an xpath filter is.
- An ``action`` is checked like an ``rpc`` input: ``must`` and ``when``
  cannot see the enclosing list entry, and error paths start at
  ``/module:action``.
- A ``when`` on a ``choice`` or ``case`` is not evaluated while
  defaults are added.
- ``mandatory`` is not checked for edit payloads.
- In ``edit``, ``delete`` and ``remove`` ignore the children of the
  node, and the ``yang:key`` of ``insert`` accepts only
  ``[name='value']`` predicates.
- With ``rollback-on-error`` or ``test-then-set`` the edit is applied
  to a copy that is simply discarded; nothing is undone.
- The XPath functions ``id()`` and ``lang()`` are accepted but not
  evaluated.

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
