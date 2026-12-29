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
    module, its features are all off.

``-o file.ydb``
    Write the schema database.  It is written only if the compile
    has no errors.

``--ietf-order``
    Treat out-of-order statements as errors instead of warnings.

``--strict-xpath``
    Treat XPath names that cannot be resolved as errors.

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

``--dump-db file.ydb``
    Open a database read-only and print a summary: modules, the
    data, rpc and notification trees, identities and features.  A
    file that is damaged, incomplete or from another version is
    refused with a message and exit status 1.

Validation
----------

::

    yangc validate -s schema.ydb file.xml ...

checks XML data against a schema database.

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
