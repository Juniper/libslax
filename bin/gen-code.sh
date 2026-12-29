#!/bin/sh
#
# This script generates header files that can generates C code that
# will allow C to discriminate between all the "atom numbers" that
# parrotdb used in a way that won't drive developers crazy.
#
# We make a wrapper for atoms.  We use wrappers like these to help the
# compiler enforce type safety and keep us sane.  Otherwise too many
# uint32_t-based types will happily be treated identically.
#

atom_generic="
paXXX_gen.h \
pa_XXX_atom_t \
pa_XXX_atom_s \
pa_atom \
pa_XXX_is_null \
pa_XXX_atom \
pa_XXX_atom_of \
pa_XXX_null_atom \
"

# Generates alloc/free/addr inline functions for typed-atom-keyed fixed arrays.
# Parameters: atom_type, elem_type, base_type, field, alloc_fn, free_fn,
#             addr_fn, build_fn, atom_of_fn, is_null_fn.
FIXED_FUNCTIONS_CODE='
static inline $elem_type *
$alloc_fn ($base_type *basep, $atom_type *atomp)
{
    if (atomp == NULL)
	return NULL;
    pa_fixed_atom_t atom = pa_fixed_alloc_atom(basep->$field);
    $elem_type *datap = pa_fixed_atom_addr(basep->$field, atom);
    *atomp = $build_fn(pa_fixed_atom_of(atom));
    return datap;
}

static inline void
$free_fn ($base_type *basep, $atom_type atom)
{
    if ($is_null_fn(atom))
	return;
    pa_fixed_free_atom(basep->$field, $atom_of_fn(atom));
}

static inline $elem_type *
$addr_fn ($base_type *basep, $atom_type atom)
{
    return ($elem_type *) pa_fixed_atom_addr(basep->$field, $atom_of_fn(atom));
}

static inline $elem_type *
$elem_fn ($base_type *basep, $atom_type atom)
{
    return ($elem_type *) pa_fixed_element(basep->$field,
					   pa_fixed_atom_of($atom_of_fn(atom)));
}
'

# Generates alloc/free/addr inline functions for pa_atom_t-keyed fixed arrays.
# Parameters: elem_type, base_type, field, alloc_fn, free_fn, addr_fn.
PLAIN_FUNCTIONS_CODE='
static inline $elem_type *
$alloc_fn ($base_type *basep, pa_atom_t *atomp)
{
    if (atomp == NULL)
	return NULL;
    pa_fixed_atom_t _fa = pa_fixed_alloc_atom(basep->$field);
    $elem_type *_datap = pa_fixed_atom_addr(basep->$field, _fa);
    *atomp = pa_fixed_atom_of(_fa);
    return _datap;
}

static inline void
$free_fn ($base_type *basep, pa_atom_t _atom)
{
    if (_atom == PA_NULL_ATOM) return;
    pa_fixed_free_atom(basep->$field, pa_fixed_atom(_atom));
}

static inline $elem_type *
$addr_fn ($base_type *basep, pa_atom_t _atom)
{
    if (_atom == PA_NULL_ATOM) return NULL;
    return ($elem_type *) pa_fixed_atom_addr(basep->$field, pa_fixed_atom(_atom));
}
'

# Like atom_generic but wraps pa_fixed_atom_t (for PA_FIXED_ATOM_TYPE style).
# Used for the libnus typed atoms that index into pa_fixed_t arrays.
FIXED_ATOM_CODE='
typedef struct $atom_struct {
    pa_fixed_atom_t $field;		/* Fixed atom number */
} $atom_type;

static inline psu_boolean_t
$is_null_fn ($atom_type atom)
{
    return pa_fixed_is_null(atom.$field);
}

static inline $atom_type
$build_fn (pa_atom_t atom)
{
    return ($atom_type){ pa_fixed_atom(atom) };
}

static inline pa_fixed_atom_t
$atom_of_fn ($atom_type atom)
{
    return atom.$field;
}

static inline $atom_type
$null_atom_fn (void)
{
    return $build_fn(PA_NULL_ATOM);
}
'

base_atoms="\
arb \
bitmap \
fixed \
istr \
istr_data \
mmap \
pat \
pat_data \
"

fixed_atoms="\
one \
two \
"

field_arb=pra_atom
field_bitmap=pba_atom
field_fixed=pfa_atom
field_istr=pia_atom
field_istr_data=pida_atom
field_mmap=pma_atom
field_pat=ppa_atom
field_pat_data=ppa_data_atom

# libnus fixed-atom typed wrappers: file, type, struct, field, is_null, build, atom_of, null_atom
atom_nus_name_id="
nus_name_id_gen.h \
nus_name_id_t \
nus_name_id_s \
nnid_atom \
nus_name_id_is_null \
nus_name_id \
nus_name_id_atom_of \
nus_name_id_null_atom \
"

atom_nus_rule_id="
nus_rule_id_gen.h \
nus_rule_id_t \
nus_rule_id_s \
nrid_atom \
nus_rule_id_is_null \
nus_rule_id \
nus_rule_id_atom_of \
nus_rule_id_null_atom \
"

atom_nus_rstate_id="
nus_rstate_id_gen.h \
nus_rstate_id_t \
nus_rstate_id_s \
nrsid_atom \
nus_rstate_id_is_null \
nus_rstate_id \
nus_rstate_id_atom_of \
nus_rstate_id_null_atom \
"

atom_nus_node_id="
nus_node_id_gen.h \
nus_node_id_t \
nus_node_id_s \
nnid_atom \
nus_node_id_is_null \
nus_node_id \
nus_node_id_atom_of \
nus_node_id_null_atom \
"

atom_nus_ns_map_id="
nus_ns_map_id_gen.h \
nus_ns_map_id_t \
nus_ns_map_id_s \
nnsid_atom \
nus_ns_map_id_is_null \
nus_ns_map_id \
nus_ns_map_id_atom_of \
nus_ns_map_id_null_atom \
"

atom_nus_srcfile_id="
nus_srcfile_id_gen.h \
nus_srcfile_id_t \
nus_srcfile_id_s \
nsfid_atom \
nus_srcfile_id_is_null \
nus_srcfile_id \
nus_srcfile_id_atom_of \
nus_srcfile_id_null_atom \
"

atom_nus_body_instr_id="
nus_body_instr_id_gen.h \
nus_body_instr_id_t \
nus_body_instr_id_s \
nbid_atom \
nus_body_instr_id_is_null \
nus_body_instr_id \
nus_body_instr_id_atom_of \
nus_body_instr_id_null_atom \
"

atom_nus_apply_id="
nus_apply_id_gen.h \
nus_apply_id_t \
nus_apply_id_s \
naid_atom \
nus_apply_id_is_null \
nus_apply_id \
nus_apply_id_atom_of \
nus_apply_id_null_atom \
"

atom_nus_op_id="
nus_op_id_gen.h \
nus_op_id_t \
nus_op_id_s \
noid_atom \
nus_op_id_is_null \
nus_op_id \
nus_op_id_atom_of \
nus_op_id_null_atom \
"

nus_fixed_atoms="\
nus_rule_id \
nus_rstate_id \
nus_node_id \
nus_ns_map_id \
nus_srcfile_id \
nus_body_instr_id \
nus_apply_id \
nus_op_id \
"

# libnus plain (pa_atom_t) typed wrappers
nus_plain_typed_atoms="\
nus_name_id \
"

# Typed-atom function sets: file, atom_type, elem_type, base_type, field,
#   alloc_fn, free_fn, addr_fn, build_fn, atom_of_fn, is_null_fn
fixed_funcs_pin_rule="
pin_rule_id_funcs_gen.h \
nus_rule_id_t \
nus_rule_t \
pin_rulebook_t \
prb_rules \
pin_rule_alloc \
pin_rule_free \
pin_rule_addr \
nus_rule_id \
nus_rule_id_atom_of \
nus_rule_id_is_null \
"

fixed_funcs_pin_rstate="
pin_rstate_id_funcs_gen.h \
nus_rstate_id_t \
nus_rstate_t \
pin_rulebook_t \
prb_states \
pin_rstate_alloc \
pin_rstate_free \
pin_rstate_addr \
nus_rstate_id \
nus_rstate_id_atom_of \
nus_rstate_id_is_null \
"

fixed_funcs_nus_node="
nus_node_gen.h \
nus_node_id_t \
nus_node_t \
nus_workspace_t \
nw_nodes \
nus_node_alloc \
nus_node_free \
nus_node_addr \
nus_node_id \
nus_node_id_atom_of \
nus_node_id_is_null \
"

fixed_funcs_nus_ns_map="
nus_ns_map_gen.h \
nus_ns_map_id_t \
nus_ns_map_t \
nus_workspace_t \
nw_ns_map \
nus_ns_map_alloc \
nus_ns_map_free \
nus_ns_map_addr \
nus_ns_map_id \
nus_ns_map_id_atom_of \
nus_ns_map_id_is_null \
"

fixed_funcs_nus_srcfile="
nus_srcfile_gen.h \
nus_srcfile_id_t \
nus_srcfile_t \
nus_workspace_t \
nw_srcfiles \
nus_srcfile_alloc \
nus_srcfile_free \
nus_srcfile_addr \
nus_srcfile_id \
nus_srcfile_id_atom_of \
nus_srcfile_id_is_null \
"

fixed_funcs_pin_body_instr="
pin_body_instr_id_funcs_gen.h \
nus_body_instr_id_t \
nus_body_instr_t \
pin_rulebook_t \
prb_body_instrs \
pin_body_instr_alloc \
pin_body_instr_free \
pin_body_instr_addr \
nus_body_instr_id \
nus_body_instr_id_atom_of \
nus_body_instr_id_is_null \
"

fixed_funcs_pin_apply="
pin_apply_id_funcs_gen.h \
nus_apply_id_t \
nus_apply_entry_t \
pin_rulebook_t \
prb_apply_entries \
pin_apply_alloc \
pin_apply_free \
pin_apply_addr \
nus_apply_id \
nus_apply_id_atom_of \
nus_apply_id_is_null \
"

fixed_funcs_pin_op="
pin_op_id_funcs_gen.h \
nus_op_id_t \
nus_op_t \
pin_rulebook_t \
prb_ops \
pin_op_alloc \
pin_op_free \
pin_op_addr \
nus_op_id \
nus_op_id_atom_of \
nus_op_id_is_null \
"

# Function sets over the workspace (libnus)
nus_fixed_func_atoms="\
nus_node \
nus_ns_map \
nus_srcfile \
"

# Function sets over the rulebook (libpin)
pin_fixed_func_atoms="\
pin_rule \
pin_rstate \
pin_body_instr \
pin_apply \
pin_op \
"

# yangc (libyangc): the id types and the functions over the schema db.
# Each entry is "name:field", where the field is the atom's member name.
yc_fixed_atoms="\
stmt:ysid_atom \
module:ymid_atom \
snode:ysnid_atom \
type:ytid_atom \
range:yrid_atom \
pattern:ypid_atom \
enum:yeid_atom \
ident:yiid_atom \
feature:yfid_atom \
expr:yxid_atom \
ext:yetid_atom \
extinst:yeiid_atom \
lref:ylid_atom \
"

# yc_list_id_t is a plain (pa_arb) atom
yc_plain_atoms="\
list:yliid_atom \
"

# Define the atom_ and fixed_funcs_ variables for one yc id type.
# The functions work on a yc_db_t, whose yd_NAME member is the table.
yc_define () {
    local name=$1 ; shift
    local field=$1 ; shift
    local id=yc_${name}_id
    local rec=$name

    # The compiler's in-process types have these names, so the db
    # records and their functions get a "_rec" suffix
    case "$name" in
    snode|type|enum|lref) rec=${name}_rec ;;
    esac

    eval "atom_$id=\"${id}_gen.h ${id}_t ${id}_s $field ${id}_is_null \
$id ${id}_atom_of ${id}_null_atom\""

    eval "fixed_funcs_yc_$name=\"yc_${name}_funcs_gen.h ${id}_t yc_${rec}_t \
yc_db_t yd_$name yc_${rec}_alloc yc_${rec}_free yc_${rec}_addr \
$id ${id}_atom_of ${id}_is_null\""
}

yc_setup () {
    local item
    for item in $yc_fixed_atoms $yc_plain_atoms; do
        yc_define ${item%%:*} ${item#*:}
    done
}

# libnus plain-atom function sets: file, elem_type, base_type, field, alloc_fn, free_fn, addr_fn
plain_nus_nodeset_chunk="
nus_nodeset_chunk_gen.h \
nus_nodeset_chunk_t \
nus_nodeset_t \
nns_workspace->nw_nodeset_chunks \
nus_nodeset_chunk_alloc \
nus_nodeset_chunk_free \
nus_nodeset_chunk_addr \
"

plain_nus_nodeset_info="
nus_nodeset_info_gen.h \
nus_nodeset_info_t \
nus_workspace_t \
nw_nodeset_info \
nus_nodeset_info_alloc \
nus_nodeset_info_free \
nus_nodeset_info_addr \
"

nus_plain_atoms="\
nus_nodeset_chunk \
nus_nodeset_info \
"

ATOM_CODE='
typedef struct $atom_struct {
    pa_atom_t $field;		/* Atom number */
} $atom_type;

static inline psu_boolean_t
$is_null_fn ($atom_type atom)
{
    return (atom.$field == PA_NULL_ATOM);
}

static inline $atom_type
$build_fn (pa_atom_t atom)
{
    return ($atom_type){ atom };
}

static inline pa_atom_t
$atom_of_fn ($atom_type atom)
{
    return atom.$field;
}

static inline $atom_type
$null_atom_fn (void)
{
    return $build_fn(PA_NULL_ATOM);
}
'
    
write_header () {
    local file=$1 ; shift
    local tag=`echo $file | sed -e 's:[/\\.]:_:g' | tr '[a-z]' '[A-Z]'`

    cat > $file <<EOF
/*
 * This file is generated automatically; do not edit
 */

#ifndef $tag
#define $tag

EOF
}

open_files=

add_open_file () {
    local file=$1 ; shift

    open_files="$open_files $file"
}

write_to_file () {
    local file=$1 ; shift
    local dir=`dirname $file`

    if [ ! -z "$dir" ]; then
	mkdir -p $dir
    fi

    match=0
    for i in $open_files; do
	if [ "$i" = "$file" ]; then
	    match=0
	fi
    done

    if [ "$match" -eq 0 ]; then
	write_header $file
    fi

    cat >> $file
}

make_one_atom() {
    local name=$1 ; shift
    local file=$1 ; shift
    local atom_type=$1 ; shift
    local atom_struct=$1 ; shift
    local field=$1 ; shift
    local is_null_fn=$1 ; shift
    local build_fn=$1 ; shift
    local atom_of_fn=$1 ; shift
    local null_atom_fn=$1 ; shift

    local rfield=`eval echo '\$field_'$name`
    if [ ! -z "$rfield" ]; then
	field=$rfield
    fi

    echo "Generating header for $name ( gen/$file ) ..."

    echo "${ATOM_CODE}" | sed \
        -e "s:\$atom_type:$atom_type:g" \
        -e "s:\$atom_struct:$atom_struct:g" \
        -e "s:\$field:$field:g" \
        -e "s:\$is_null_fn:$is_null_fn:g" \
        -e "s:\$build_fn:$build_fn:g" \
        -e "s:\$atom_of_fn:$atom_of_fn:g" \
        -e "s:\$null_atom_fn:$null_atom_fn:g" \
	| write_to_file gen/$file

    add_open_file gen/$file
}

write_trailers () {
    for f in $open_files; do
	cat >> $f <<EOF
#endif /* EOF */
EOF
    done
}

make_one_named_atom() {
    local name=$1 ; shift

    args=`eval echo '\$atom_'$name`
    if [ -z "$args" ]; then
	args=`echo $atom_generic | sed -e "s:XXX:$name:g"`
    fi

    make_one_atom $name $args
}

make_one_fixed_atom() {
    local name=$1 ; shift
    local file=$1 ; shift
    local atom_type=$1 ; shift
    local atom_struct=$1 ; shift
    local field=$1 ; shift
    local is_null_fn=$1 ; shift
    local build_fn=$1 ; shift
    local atom_of_fn=$1 ; shift
    local null_atom_fn=$1 ; shift

    echo "Generating fixed header for $name ( gen/$file ) ..."

    echo "${FIXED_ATOM_CODE}" | sed \
        -e "s:\$atom_type:$atom_type:g" \
        -e "s:\$atom_struct:$atom_struct:g" \
        -e "s:\$field:$field:g" \
        -e "s:\$is_null_fn:$is_null_fn:g" \
        -e "s:\$build_fn:$build_fn:g" \
        -e "s:\$atom_of_fn:$atom_of_fn:g" \
        -e "s:\$null_atom_fn:$null_atom_fn:g" \
	| write_to_file gen/$file

    add_open_file gen/$file
}

make_one_fixed_named_atom() {
    local name=$1 ; shift

    args=`eval echo '\$atom_'$name`
    make_one_fixed_atom $name $args
}

make_one_fixed_funcs_atom() {
    local name=$1 ; shift
    local file=$1 ; shift
    local atom_type=$1 ; shift
    local elem_type=$1 ; shift
    local base_type=$1 ; shift
    local field=$1 ; shift
    local alloc_fn=$1 ; shift
    local free_fn=$1 ; shift
    local addr_fn=$1 ; shift
    local build_fn=$1 ; shift
    local atom_of_fn=$1 ; shift
    local is_null_fn=$1 ; shift

    local elem_fn="${addr_fn%addr}element"

    echo "Generating fixed functions for $name ( gen/$file ) ..."

    echo "${FIXED_FUNCTIONS_CODE}" | sed \
        -e "s:\$atom_type:$atom_type:g" \
        -e "s:\$elem_type:$elem_type:g" \
        -e "s:\$base_type:$base_type:g" \
        -e "s:\$field:$field:g" \
        -e "s:\$alloc_fn:$alloc_fn:g" \
        -e "s:\$free_fn:$free_fn:g" \
        -e "s:\$addr_fn:$addr_fn:g" \
        -e "s:\$elem_fn:$elem_fn:g" \
        -e "s:\$build_fn:$build_fn:g" \
        -e "s:\$atom_of_fn:$atom_of_fn:g" \
        -e "s:\$is_null_fn:$is_null_fn:g" \
        | write_to_file gen/$file

    add_open_file gen/$file
}

make_one_fixed_funcs_named_atom() {
    local name=$1 ; shift

    args=`eval echo '\$fixed_funcs_'$name`
    make_one_fixed_funcs_atom $name $args
}

make_one_plain_atom() {
    local name=$1 ; shift
    local file=$1 ; shift
    local elem_type=$1 ; shift
    local base_type=$1 ; shift
    local field=$1 ; shift
    local alloc_fn=$1 ; shift
    local free_fn=$1 ; shift
    local addr_fn=$1 ; shift

    echo "Generating plain functions for $name ( gen/$file ) ..."

    echo "${PLAIN_FUNCTIONS_CODE}" | sed \
        -e "s:\$elem_type:$elem_type:g" \
        -e "s:\$base_type:$base_type:g" \
        -e "s:\$field:$field:g" \
        -e "s:\$alloc_fn:$alloc_fn:g" \
        -e "s:\$free_fn:$free_fn:g" \
        -e "s:\$addr_fn:$addr_fn:g" \
        | write_to_file gen/$file

    add_open_file gen/$file
}

make_one_plain_named_atom() {
    local name=$1 ; shift

    args=`eval echo '\$plain_'$name`
    make_one_plain_atom $name $args
}

do_work() {
    local name
    for name in $base_atoms; do
	make_one_named_atom $name
    done

    write_trailers
}

do_one() {
    make_one_named_atom $1
}

# libnus: the id types, and the functions over the workspace
do_nus() {
    local name
    for name in $nus_fixed_atoms; do
	make_one_fixed_named_atom $name
    done
    for name in $nus_fixed_func_atoms; do
	make_one_fixed_funcs_named_atom $name
    done
    for name in $nus_plain_atoms; do
	make_one_plain_named_atom $name
    done
    for name in $nus_plain_typed_atoms; do
	make_one_named_atom $name
    done

    write_trailers
}

# libpin: the functions over the rulebook
do_pin() {
    local name
    for name in $pin_fixed_func_atoms; do
	make_one_fixed_funcs_named_atom $name
    done

    write_trailers
}

# libyangc: the id types, and the functions over the schema db
do_yc() {
    local item
    local name

    yc_setup

    for item in $yc_fixed_atoms; do
        name=${item%%:*}
        make_one_fixed_named_atom yc_${name}_id
        make_one_fixed_funcs_named_atom yc_$name
    done
    for item in $yc_plain_atoms; do
        name=${item%%:*}
        make_one_named_atom yc_${name}_id
    done

    write_trailers
}

job=$1
if [ -z "$job" ]; then
    job=work
else
    shift
fi

do_$job $*

exit 0
