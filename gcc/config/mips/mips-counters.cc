/* Loops that end on a pointer rather than on a counter, for the PSP's
   Allegrex.
   Copyright (C) 2027 hlide

This file is part of GCC.

GCC is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 3, or (at your option)
any later version.

GCC is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with GCC; see the file COPYING3.  If not see
<http://www.gnu.org/licenses/>.  */

/* The Allegrex has no address with an index, so ivopts walks an array with a
   pointer.  In

     for (i = 0; i < n; ++i) if (v[i] == x) break;
     return i;

   it keeps I beside the pointer: the loop has two exits, so ivopts can't
   prove that the pointer may stand in for I in the test, and I is needed
   after the loop.  This pass runs after ivopts.  It takes the counters that
   only serve such tests, or after the loop, and computes them from the
   pointer P:

     I = I0 + (P - P0) / SIZE

   The loop reads or writes through P each time around, at places SIZE bytes
   apart that all belong to one object, which has less than 2GB.  So P never
   comes twice to the same value, and the division has no remainder.  A test
   I == N becomes P == P0 + (N - I0) * SIZE.  If N - I0 is so large that the
   loop can't go that far, the product could be a place that P does reach:
   the difference is then limited.

   After the loop, I often is an index in the same array again, as in an
   insertion sort: P gives this address at once, with no division.  */

#define IN_TARGET_CODE 1

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "target.h"
#include "rtl.h"
#include "tree.h"
#include "gimple.h"
#include "ssa.h"
#include "tree-pass.h"
#include "cfghooks.h"
#include "gimple-pretty-print.h"
#include "alias.h"
#include "fold-const.h"
#include "gimplify.h"
#include "gimple-iterator.h"
#include "gimplify-me.h"
#include "tree-cfg.h"
#include "tree-into-ssa.h"
#include "tree-phinodes.h"
#include "ssa-iterators.h"
#include "cfgloop.h"
#include "tree-scalar-evolution.h"
#include "tree-ssa-loop.h"
#include "tree-ssa-loop-manip.h"
#include "tree-ssa-dce.h"
#include "tree-ssa.h"
#include "tree-affine.h"
#include "gimple-range.h"
#include "sreal.h"
#include "context.h"

namespace {

typedef hash_map<tree, name_expansion *> expansions;

/* A variable of the loop that changes by STEP each time around.  */

struct variable
{
  tree phi, next;	/* Its value before and after the step.  */
  tree base;
  HOST_WIDE_INT step;
};

/* What is known of a name after the loop.  It is an index I, or an offset
   I * SIZE, and PLACE is ORIGIN + I * SIZE.  */

struct index_info
{
  bool offset;
  tree place;
};

class counter_loop
{
public:
  counter_loop (class loop *l, expansions **c, hash_set<tree> *d)
    : loop (l), cache (c), done (d) {}
  bool run ();
  bool move_steps ();

private:
  bool find_variable (gphi *, variable *);
  bool find_pointer ();
  bool accesses_memory (tree);
  bool scan_counter (tree, bool);
  bool scan_index (tree, bool);
  bool scan_uses ();
  void expand (tree, aff_tree *);
  void add (aff_tree *, tree, HOST_WIDE_INT);
  void cancel_variables (aff_tree *);
  bool usable_at (aff_tree *, basic_block);
  tree pointer_for (bool next, basic_block, HOST_WIDE_INT *);
  tree place_of (tree);
  tree place_for (tree, tree, tree);
  tree exit_value (gphi *, edge);
  void change_test (gcond *);
  void change_index (gphi *);
  tree access_after_step (tree);
  bool both_alive ();
  bool scan_step ();
  void move_step ();
  bool used_after (tree);

  class loop *loop;
  expansions **cache;
  hash_set<tree> *done;
  variable counter, pointer;
  HOST_WIDE_INT size;
  aff_tree origin;

  /* The names of the loop that are equal to the counter: false before the
     step, true after it.  */
  hash_map<tree, bool> names;
  auto_vec<gcond *> tests;
  auto_vec<gphi *> exits;

  hash_map<tree, index_info> indexes;
  auto_vec<gimple *> addresses;
  /* References to arrays, and the name that is the index.  */
  auto_vec<std::pair<gimple *, tree>> arrays;

  /* For MOVE_STEP.  */
  bool step_in_latch;
  auto_vec<gimple *> copies, accesses;
};

static bool
is_word (tree type)
{
  return ((INTEGRAL_TYPE_P (type) || POINTER_TYPE_P (type))
	  && TYPE_PRECISION (type) == 32);
}

/* If STMT copies a word, perhaps into another type, return its result.  */

static tree
copied_word (gimple *stmt)
{
  if (is_gimple_assign (stmt)
      && (gimple_assign_rhs_code (stmt) == SSA_NAME
	  || CONVERT_EXPR_CODE_P (gimple_assign_rhs_code (stmt)))
      && TREE_CODE (gimple_assign_lhs (stmt)) == SSA_NAME
      && is_word (TREE_TYPE (gimple_assign_lhs (stmt)))
      && is_word (TREE_TYPE (gimple_assign_rhs1 (stmt))))
    return gimple_assign_lhs (stmt);
  return NULL_TREE;
}

/* What VALUE is a copy of.  ivopts leaves such copies before the loops, and
   the sums of tree-affine.cc stop there.  */

static tree
source_of (tree value)
{
  while (TREE_CODE (value) == SSA_NAME
	 && copied_word (SSA_NAME_DEF_STMT (value)))
    {
      tree from = gimple_assign_rhs1 (SSA_NAME_DEF_STMT (value));
      if (TREE_CODE (from) == SSA_NAME
	  && SSA_NAME_OCCURS_IN_ABNORMAL_PHI (from))
	break;
      value = from;
    }
  return value;
}

/* VALUE, a pointer or an integer of 32 bits, as a sum.  */

void
counter_loop::expand (tree value, aff_tree *sum)
{
  value = source_of (value);
  tree_to_aff_combination_expand (value, TREE_TYPE (value), sum, cache);
  aff_combination_convert (sum, unsigned_type_node);
}

static void
add_constant (aff_tree *sum, HOST_WIDE_INT value)
{
  aff_tree term;
  aff_combination_const (&term, unsigned_type_node, value);
  aff_combination_add (sum, &term);
}

/* Add VALUE * FACTOR to SUM.  */

void
counter_loop::add (aff_tree *sum, tree value, HOST_WIDE_INT factor)
{
  aff_tree term;
  expand (value, &term);
  aff_combination_scale (&term, factor);
  aff_combination_add (sum, &term);
}

/* If VALUE is, or copies, a variable of a loop that changes by a constant,
   return true and describe it in IV and L.  */

static bool
outer_variable (tree value, affine_iv *iv, class loop **l)
{
  STRIP_NOPS (value);
  value = source_of (value);
  if (TREE_CODE (value) != SSA_NAME
      || !is_word (TREE_TYPE (value))
      || gimple_code (SSA_NAME_DEF_STMT (value)) != GIMPLE_PHI)
    return false;
  basic_block bb = gimple_bb (SSA_NAME_DEF_STMT (value));
  *l = bb->loop_father;
  return ((*l)->header == bb
	  && simple_iv (*l, *l, value, iv, false)
	  && tree_fits_shwi_p (iv->step));
}

/* SUM may have several variables of an outer loop, as the index I and a
   pointer that goes along with it.  Where their changes cancel, put what
   they are when that loop begins.  */

void
counter_loop::cancel_variables (aff_tree *sum)
{
  for (unsigned i = 0; i < sum->n; ++i)
    for (unsigned j = i + 1; j < sum->n; ++j)
      {
	affine_iv a, b;
	class loop *l, *m;
	if (!outer_variable (sum->elts[i].val, &a, &l)
	    || !outer_variable (sum->elts[j].val, &b, &m)
	    || l != m)
	  continue;
	HOST_WIDE_INT p = sum->elts[i].coef.to_shwi ();
	HOST_WIDE_INT q = sum->elts[j].coef.to_shwi ();
	p = sext_hwi (p, 32), q = sext_hwi (q, 32);
	if (sext_hwi (p * sext_hwi (tree_to_shwi (a.step), 32)
		      + q * sext_hwi (tree_to_shwi (b.step), 32), 32) != 0)
	  continue;
	aff_combination_remove_elt (sum, j);
	aff_combination_remove_elt (sum, i);
	add (sum, a.base, p);
	add (sum, b.base, q);
	i = -1U;
	break;
      }
}

static bool
known_in (tree value, basic_block bb)
{
  if (TREE_CODE (value) != SSA_NAME)
    return is_gimple_min_invariant (value);
  basic_block def = gimple_bb (SSA_NAME_DEF_STMT (value));
  return !def || dominated_by_p (CDI_DOMINATORS, bb, def);
}

static tree
find_unknown (tree *tp, int *walk_subtrees, void *data)
{
  if (TYPE_P (*tp))
    *walk_subtrees = 0;
  else if (TREE_CODE (*tp) == SSA_NAME
	   && !known_in (*tp, (basic_block) data))
    return *tp;
  return NULL_TREE;
}

/* Return true if SUM can be computed at the end of BB, in a few
   instructions.  */

bool
counter_loop::usable_at (aff_tree *sum, basic_block bb)
{
  if (sum->n > 3 || sum->rest || !sum->offset.is_constant ())
    return false;
  for (unsigned i = 0; i < sum->n; ++i)
    if (walk_tree (&sum->elts[i].val, find_unknown, bb, NULL))
      return false;
  return true;
}

/* A new name for VALUE, computed by statements added to SEQ.  */

static tree
compute (tree value, gimple_seq *seq)
{
  gimple_seq stmts;
  value = force_gimple_operand (unshare_expr (value), &stmts, true, NULL_TREE);
  gimple_seq_add_seq (seq, stmts);
  return value;
}

bool
counter_loop::find_variable (gphi *phi, variable *v)
{
  v->phi = gimple_phi_result (phi);
  affine_iv iv;
  if (virtual_operand_p (v->phi)
      || !is_word (TREE_TYPE (v->phi))
      || SSA_NAME_OCCURS_IN_ABNORMAL_PHI (v->phi)
      || !simple_iv (loop, loop, v->phi, &iv, false)
      || !tree_fits_shwi_p (iv.step))
    return false;
  v->next = PHI_ARG_DEF_FROM_EDGE (phi, loop_latch_edge (loop));
  v->base = PHI_ARG_DEF_FROM_EDGE (phi, loop_preheader_edge (loop));
  v->step = sext_hwi (tree_to_shwi (iv.step), 32);
  return (v->step
	  && TREE_CODE (v->next) == SSA_NAME
	  && !SSA_NAME_OCCURS_IN_ABNORMAL_PHI (v->next)
	  && is_gimple_assign (SSA_NAME_DEF_STMT (v->next)));
}

/* Return true if the loop reads or writes through NAME each time around.  */

bool
counter_loop::accesses_memory (tree name)
{
  use_operand_p use;
  imm_use_iterator iterator;
  FOR_EACH_IMM_USE_FAST (use, iterator, name)
    {
      gimple *stmt = USE_STMT (use);
      if (is_gimple_debug (stmt)
	  || !gimple_bb (stmt)
	  || !flow_bb_inside_loop_p (loop, gimple_bb (stmt))
	  || !is_gimple_assign (stmt))
	continue;
      if (tree copy = copied_word (stmt))
	{
	  if (accesses_memory (copy))
	    return true;
	  continue;
	}
      if (!gimple_assign_single_p (stmt)
	  || !dominated_by_p (CDI_DOMINATORS, loop->latch, gimple_bb (stmt)))
	continue;
      for (tree side : { gimple_assign_lhs (stmt), gimple_assign_rhs1 (stmt) })
	{
	  if (TREE_CODE (side) == ADDR_EXPR)
	    continue;
	  tree ref = get_base_address (side);
	  if (ref
	      && (TREE_CODE (ref) == MEM_REF
		  || (TREE_CODE (ref) == TARGET_MEM_REF
		      && !TMR_INDEX (ref) && !TMR_INDEX2 (ref)))
	      && TREE_OPERAND (ref, 0) == name)
	    return true;
	}
    }
  return false;
}

/* Find a pointer that goes along with the counter.  */

bool
counter_loop::find_pointer ()
{
  for (gphi_iterator i = gsi_start_phis (loop->header); !gsi_end_p (i);
       gsi_next (&i))
    if (gimple_phi_result (i.phi ()) != counter.phi
	&& find_variable (i.phi (), &pointer)
	&& TYPE_UNSIGNED (TREE_TYPE (pointer.phi)))
      {
	size = pointer.step * counter.step;
	if (size > 0
	    && size <= 1024
	    && pow2p_hwi (size)
	    && (accesses_memory (pointer.phi)
		|| accesses_memory (pointer.next)))
	  return true;
      }
  return false;
}

/* NAME is the counter, after its step if NEXT.  Return false if the loop
   needs it for something else than what this pass can change.  */

bool
counter_loop::scan_counter (tree name, bool next)
{
  if (names.put (name, next))
    return true;
  use_operand_p use;
  imm_use_iterator iterator;
  FOR_EACH_IMM_USE_FAST (use, iterator, name)
    {
      gimple *stmt = USE_STMT (use);
      if (is_gimple_debug (stmt))
	continue;
      if (gphi *phi = dyn_cast<gphi *> (stmt))
	{
	  edge e = gimple_phi_arg_edge (phi, PHI_ARG_INDEX_FROM_USE (use));
	  if (!flow_bb_inside_loop_p (loop, e->dest))
	    {
	      if ((e->flags & EDGE_COMPLEX)
		  || SSA_NAME_OCCURS_IN_ABNORMAL_PHI (gimple_phi_result (phi)))
		return false;
	      if (!exits.contains (phi))
		exits.safe_push (phi);
	    }
	  else if (gimple_phi_result (phi) != counter.phi)
	    return false;
	  continue;
	}
      if (!flow_bb_inside_loop_p (loop, gimple_bb (stmt)))
	return false;
      if (gcond *cond = dyn_cast<gcond *> (stmt))
	{
	  tree limit = gimple_cond_rhs (cond);
	  if ((gimple_cond_code (cond) != EQ_EXPR
	       && gimple_cond_code (cond) != NE_EXPR)
	      || gimple_cond_lhs (cond) != name
	      || !is_word (TREE_TYPE (limit))
	      || !known_in (limit, loop_preheader_edge (loop)->src))
	    return false;
	  tests.safe_push (cond);
	  continue;
	}
      if (gimple_get_lhs (stmt) == counter.next)
	continue;
      tree copy = copied_word (stmt);
      if (!copy || !scan_counter (copy, next))
	return false;
    }
  return true;
}

/* If the only use of NAME in STMT, an assignment, is as the index of an
   array with elements of SIZE bytes, return where this reference is.  */

static tree *
indexed_array (gimple *stmt, tree name, HOST_WIDE_INT size)
{
  if (!gimple_assign_single_p (stmt))
    return NULL;
  ssa_op_iter iterator;
  tree use;
  unsigned uses = 0;
  FOR_EACH_SSA_TREE_OPERAND (use, stmt, iterator, SSA_OP_USE)
    uses += use == name;
  if (uses != 1)
    return NULL;
  for (unsigned i = 0; i < 2; ++i)
    for (tree *ref = gimple_op_ptr (stmt, i); handled_component_p (*ref);
	 ref = &TREE_OPERAND (*ref, 0))
      if (TREE_CODE (*ref) == ARRAY_REF && TREE_OPERAND (*ref, 1) == name)
	{
	  tree unit = array_ref_element_size (*ref);
	  return (tree_fits_shwi_p (unit) && tree_to_shwi (unit) == size
		  && integer_zerop (array_ref_low_bound (*ref))
		  ? ref : NULL);
	}
  return NULL;
}

/* NAME is the counter after the loop, or its product by SIZE if OFFSET.
   Return true if it only serves to compute addresses.  */

bool
counter_loop::scan_index (tree name, bool offset)
{
  if (SSA_NAME_OCCURS_IN_ABNORMAL_PHI (name))
    return false;
  bool existed;
  index_info &info = indexes.get_or_insert (name, &existed);
  if (existed)
    return info.offset == offset;
  info.offset = offset;
  info.place = NULL_TREE;

  use_operand_p use;
  imm_use_iterator iterator;
  FOR_EACH_IMM_USE_FAST (use, iterator, name)
    {
      gimple *stmt = USE_STMT (use);
      if (is_gimple_debug (stmt))
	continue;
      if (gphi *phi = dyn_cast<gphi *> (stmt))
	{
	  /* The other ways to come there must be able to compute it.  */
	  unsigned i;
	  for (i = 0; i < gimple_phi_num_args (phi); ++i)
	    if (gimple_phi_arg_edge (phi, i)->flags & EDGE_COMPLEX)
	      return false;
	  if (!scan_index (gimple_phi_result (phi), offset))
	    return false;
	  continue;
	}
      if (!is_gimple_assign (stmt))
	return false;
      if (tree *ref = offset ? NULL : indexed_array (stmt, name, size))
	{
	  tree array = unshare_expr (TREE_OPERAND (*ref, 0));
	  array = build_fold_addr_expr (array);
	  aff_tree rest = origin;
	  aff_combination_scale (&rest, -1);
	  add (&rest, fold_convert (unsigned_type_node, array), 1);
	  if (rest.n > 1
	      || !usable_at (&rest, gimple_bb (stmt))
	      || arrays.contains (std::make_pair (stmt, name)))
	    return false;
	  arrays.safe_push (std::make_pair (stmt, name));
	  continue;
	}
      tree lhs = gimple_assign_lhs (stmt);
      if (tree copy = copied_word (stmt))
	{
	  if (!scan_index (copy, offset))
	    return false;
	  continue;
	}
      if (TREE_CODE (lhs) != SSA_NAME || !is_word (TREE_TYPE (lhs)))
	return false;
      tree_code code = gimple_assign_rhs_code (stmt);
      tree other = gimple_assign_rhs2 (stmt);
      if ((code == PLUS_EXPR || code == POINTER_PLUS_EXPR) && other == name)
	other = gimple_assign_rhs1 (stmt);
      if (code != PLUS_EXPR && code != POINTER_PLUS_EXPR
	  && gimple_assign_rhs1 (stmt) != name)
	return false;
      if (code == PLUS_EXPR && TREE_CODE (other) == INTEGER_CST)
	{
	  if (!scan_index (lhs, offset))
	    return false;
	}
      else if (!offset
	       && ((code == MULT_EXPR && tree_fits_shwi_p (other)
		    && tree_to_shwi (other) == size)
		   || (code == LSHIFT_EXPR && tree_fits_shwi_p (other)
		       && tree_to_shwi (other) == exact_log2 (size))))
	{
	  if (!scan_index (lhs, true))
	    return false;
	}
      else if ((offset || size == 1)
	       && (code == PLUS_EXPR || code == POINTER_PLUS_EXPR)
	       && other != name
	       && gimple_assign_rhs1 (stmt) != gimple_assign_rhs2 (stmt))
	{
	  /* An address: ORIGIN goes away if it is in the same array.  */
	  aff_tree rest = origin;
	  aff_combination_scale (&rest, -1);
	  add (&rest, other, 1);
	  if (rest.n > 1
	      || !usable_at (&rest, gimple_bb (stmt))
	      || addresses.contains (stmt))
	    return false;
	  addresses.safe_push (stmt);
	}
      else
	return false;
    }
  return true;
}

/* All that SCAN_INDEX has found in PHIs must be known on their edges.  */

bool
counter_loop::scan_uses ()
{
  for (gphi *phi : exits)
    if (!scan_index (gimple_phi_result (phi), false))
      return false;
  for (auto entry : indexes)
    if (gphi *phi = dyn_cast<gphi *> (SSA_NAME_DEF_STMT (entry.first)))
      for (unsigned i = 0; i < gimple_phi_num_args (phi); ++i)
	{
	  tree arg = gimple_phi_arg_def (phi, i);
	  if (names.get (arg) || indexes.get (arg))
	    continue;
	  aff_tree sum = origin;
	  add (&sum, arg, entry.second.offset ? 1 : size);
	  if (!usable_at (&sum, gimple_phi_arg_edge (phi, i)->src))
	    return false;
	}
  return !addresses.is_empty () || !arrays.is_empty ();
}

/* A name for the pointer that can be used in BB, where the counter is known,
   after its step if NEXT.  Set *MORE to what has to be added to it to have
   the place that the counter gives.  */

tree
counter_loop::pointer_for (bool next, basic_block bb, HOST_WIDE_INT *more)
{
  if (next && !step_in_latch && known_in (pointer.next, bb))
    {
      *more = 0;
      return pointer.next;
    }
  *more = next ? pointer.step : 0;
  return pointer.phi;
}

/* The place, ORIGIN + I * SIZE, for the index or offset NAME.  */

tree
counter_loop::place_of (tree name)
{
  index_info *info = indexes.get (name);
  if (info->place)
    return info->place;
  bool offset = info->offset;
  gimple *def = SSA_NAME_DEF_STMT (name);
  if (gphi *phi = dyn_cast<gphi *> (def))
    {
      basic_block bb = gimple_bb (phi);
      tree place = make_ssa_name (unsigned_type_node);
      info->place = place;
      gphi *places = create_phi_node (place, bb);
      for (unsigned i = 0; i < gimple_phi_num_args (phi); ++i)
	{
	  edge e = gimple_phi_arg_edge (phi, i);
	  tree arg = gimple_phi_arg_def (phi, i), value;
	  gimple_seq seq = NULL;
	  if (bool *next = names.get (arg))
	    {
	      HOST_WIDE_INT more;
	      value = pointer_for (*next, e->src, &more);
	      value = fold_convert (unsigned_type_node, value);
	      if (more)
		value = fold_build2 (PLUS_EXPR, unsigned_type_node, value,
				     build_int_cst (unsigned_type_node, more));
	      value = compute (value, &seq);
	    }
	  else if (indexes.get (arg))
	    value = place_of (arg);
	  else
	    {
	      aff_tree sum = origin;
	      add (&sum, arg, offset ? 1 : size);
	      value = compute (aff_combination_to_tree (&sum), &seq);
	    }
	  if (seq)
	    gsi_insert_seq_on_edge (e, seq);
	  add_phi_arg (places, value, e, UNKNOWN_LOCATION);
	}
      return place;
    }

  tree from = gimple_assign_rhs1 (def), value;
  if (!indexes.get (from))
    from = gimple_assign_rhs2 (def);
  value = place_of (from);
  if (gimple_assign_rhs_code (def) == PLUS_EXPR)
    {
      tree other = gimple_assign_rhs1 (def);
      if (other == from)
	other = gimple_assign_rhs2 (def);
      HOST_WIDE_INT more = TREE_INT_CST_LOW (other);
      if (!offset)
	more *= size;
      value = fold_build2 (PLUS_EXPR, unsigned_type_node, value,
			   build_int_cst (unsigned_type_node,
					  sext_hwi (more, 32)));
      gimple_seq seq = NULL;
      value = compute (value, &seq);
      gimple_stmt_iterator gsi = gsi_for_stmt (def);
      gsi_insert_seq_after (&gsi, seq, GSI_SAME_STMT);
    }
  indexes.get (name)->place = value;
  return value;
}

/* The address START + I * SIZE, of type TYPE, for the index or offset NAME.  */

tree
counter_loop::place_for (tree name, tree start, tree type)
{
  aff_tree sum = origin, place;
  aff_combination_scale (&sum, -1);
  add (&sum, start, 1);
  aff_combination_elt (&place, unsigned_type_node, place_of (name));
  aff_combination_add (&sum, &place);
  return fold_convert (type, aff_combination_to_tree (&sum));
}

/* If E is taken when the counter is equal to some value, return this value.
   PHI is where the counter goes.  */

tree
counter_loop::exit_value (gphi *phi, edge e)
{
  gcond *cond = safe_dyn_cast<gcond *> (*gsi_last_bb (e->src));
  tree arg = PHI_ARG_DEF_FROM_EDGE (phi, e);
  if (!cond || !tests.contains (cond)
      || !(e->flags & (gimple_cond_code (cond) == EQ_EXPR
		       ? EDGE_TRUE_VALUE : EDGE_FALSE_VALUE))
      || *names.get (arg) != *names.get (gimple_cond_lhs (cond)))
    return NULL_TREE;
  tree limit = gimple_cond_rhs (cond);
  if (!useless_type_conversion_p (TREE_TYPE (arg), TREE_TYPE (limit)))
    return (CONSTANT_CLASS_P (limit)
	    ? fold_convert (TREE_TYPE (arg), limit) : NULL_TREE);
  return limit;
}

/* Make COND test the pointer.  */

void
counter_loop::change_test (gcond *cond)
{
  tree limit = gimple_cond_rhs (cond);
  bool next = *names.get (gimple_cond_lhs (cond));
  edge entry = loop_preheader_edge (loop);
  HOST_WIDE_INT more;
  tree name = pointer_for (next, gimple_bb (cond), &more);
  gimple_seq seq = NULL;

  /* How many steps before the test succeeds.  */
  aff_tree steps;
  expand (limit, &steps);
  add (&steps, counter.base, -1);
  add_constant (&steps, next ? -counter.step : 0);
  aff_combination_scale (&steps, counter.step);

  bool safe = size == 1;
  HOST_WIDE_INT most = (HOST_WIDE_INT_1 << 31) / size;
  if (!safe && steps.n == 0)
    safe = ((steps.offset.to_constant ().to_uhwi () & 0xffffffff)
	    <= (unsigned HOST_WIDE_INT) most);
  tree count = NULL_TREE;
  bool positive = false;
  if (!safe)
    {
      int_range_max a, b;
      tree type = TREE_TYPE (limit);
      range_query *query = get_range_query (cfun);
      tree base = counter.base;
      if (types_compatible_p (type, TREE_TYPE (base))
	  && query->range_on_edge (a, entry, limit)
	  && query->range_on_edge (b, entry, base)
	  && !a.undefined_p () && !b.undefined_p ())
	{
	  signop sign = TYPE_SIGN (type);
	  widest_int low = widest_int::from (a.lower_bound (), sign);
	  widest_int high = widest_int::from (a.upper_bound (), sign);
	  widest_int low0 = widest_int::from (b.lower_bound (), sign);
	  widest_int high0 = widest_int::from (b.upper_bound (), sign);
	  widest_int first = low - high0, last = high - low0;
	  if (counter.step < 0)
	    std::swap (first, last), first = -first, last = -last;
	  if (next)
	    first -= 1, last -= 1;
	  positive = first >= 0 && last < (HOST_WIDE_INT_1 << 31);
	  safe = first >= 0 && last <= most;
	}
    }
  tree place;
  if (safe)
    {
      aff_tree sum = origin;
      add (&sum, limit, size);
      add_constant (&sum, -more);
      place = compute (aff_combination_to_tree (&sum), &seq);
    }
  else
    {
      tree type = positive ? integer_type_node : unsigned_type_node;
      count = compute (fold_convert (type, aff_combination_to_tree (&steps)),
		       &seq);
      count = fold_build2 (MIN_EXPR, type, count, build_int_cst (type, most));
      count = compute (fold_convert (unsigned_type_node, count), &seq);
      aff_tree sum, product;
      expand (pointer.base, &sum);
      add_constant (&sum, next ? pointer.step - more : 0);
      aff_combination_elt (&product, unsigned_type_node, count);
      aff_combination_scale (&product, pointer.step);
      aff_combination_add (&sum, &product);
      place = compute (aff_combination_to_tree (&sum), &seq);
    }
  place = compute (fold_convert (TREE_TYPE (name), place), &seq);
  if (seq)
    gsi_insert_seq_on_edge (entry, seq);
  gimple_cond_set_lhs (cond, name);
  gimple_cond_set_rhs (cond, place);
  update_stmt (cond);
}

/* PHI has the counter after the loop, as a number.  */

void
counter_loop::change_index (gphi *phi)
{
  auto_vec<edge> edges;
  for (unsigned i = 0; i < gimple_phi_num_args (phi); ++i)
    if (names.get (gimple_phi_arg_def (phi, i)))
      edges.safe_push (gimple_phi_arg_edge (phi, i));
  for (edge e : edges)
    {
      tree arg = PHI_ARG_DEF_FROM_EDGE (phi, e);
      tree value = exit_value (phi, e);
      if (!value)
	{
	  HOST_WIDE_INT more;
	  tree name = pointer_for (*names.get (arg), e->src, &more);
	  gimple_seq seq = NULL;
	  tree distance
	    = fold_build2 (MINUS_EXPR, unsigned_type_node,
			   fold_convert (unsigned_type_node, name),
			   fold_convert (unsigned_type_node, pointer.base));
	  distance = compute (fold_convert (integer_type_node, distance), &seq);
	  if (size > 1)
	    distance = compute (build2 (EXACT_DIV_EXPR, integer_type_node,
					distance,
					build_int_cst (integer_type_node,
						       size)), &seq);
	  aff_tree sum;
	  expand (counter.base, &sum);
	  add_constant (&sum, more ? counter.step : 0);
	  add (&sum, distance, 1);
	  value = compute (fold_convert (TREE_TYPE (arg),
					 aff_combination_to_tree (&sum)),
			   &seq);
	  basic_block bb = split_edge (e);
	  gimple_stmt_iterator gsi = gsi_after_labels (bb);
	  gsi_insert_seq_before (&gsi, seq, GSI_SAME_STMT);
	  e = single_succ_edge (bb);
	}
      SET_PHI_ARG_DEF_ON_EDGE (phi, e, value);
    }
}

/* Return true if the value of the pointer before its step would be needed on
   a way out that is after this step: both values would then be alive, as the
   counter and the pointer are now.  */

bool
counter_loop::both_alive ()
{
  basic_block step = gimple_bb (SSA_NAME_DEF_STMT (pointer.next));
  for (gphi *phi : exits)
    for (unsigned i = 0; i < gimple_phi_num_args (phi); ++i)
      {
	bool *next = names.get (gimple_phi_arg_def (phi, i));
	if (next && !*next
	    && dominated_by_p (CDI_DOMINATORS,
			       gimple_phi_arg_edge (phi, i)->src, step))
	  return true;
      }
  return false;
}

/* The memory reference of SIDE, a side of an assignment, if its base is a
   copy of the pointer after its step.  */

tree
counter_loop::access_after_step (tree side)
{
  if (TREE_CODE (side) == ADDR_EXPR)
    return NULL_TREE;
  tree ref = get_base_address (side);
  if (ref
      && (TREE_CODE (ref) == MEM_REF || TREE_CODE (ref) == TARGET_MEM_REF)
      && TREE_CODE (TREE_OPERAND (ref, 0)) == SSA_NAME
      && copies.contains (SSA_NAME_DEF_STMT (TREE_OPERAND (ref, 0))))
    return ref;
  return NULL_TREE;
}

/* In a loop that only tests what it reads, as

     P = PHI <P0, P2>;  P2 = P + 4;  X = MEM[P2 - 4];  if (X ...)

   what is needed after the loop is often P.  Return true if the step can
   go to the latch: then P2 and P have the same register, and the step is
   in a delay slot that does nothing when the loop ends.  */

bool
counter_loop::scan_step ()
{
  copies.truncate (0);
  accesses.truncate (0);
  gimple *step = SSA_NAME_DEF_STMT (pointer.next);
  if (!tests.is_empty ()
      || gimple_assign_rhs1 (step) != pointer.phi
      || gimple_bb (step) == loop->latch)
    return false;

  use_operand_p use, use2;
  imm_use_iterator iterator, iterator2;
  FOR_EACH_IMM_USE_FAST (use, iterator, pointer.next)
    {
      gimple *stmt = USE_STMT (use);
      if (is_gimple_debug (stmt)
	  || (gimple_code (stmt) == GIMPLE_PHI
	      && gimple_phi_result (stmt) == pointer.phi))
	continue;
      tree copy = copied_word (stmt);
      if (!copy)
	return false;
      copies.safe_push (stmt);
      FOR_EACH_IMM_USE_FAST (use2, iterator2, copy)
	{
	  gimple *access = USE_STMT (use2);
	  if (is_gimple_debug (access))
	    continue;
	  if (!gimple_assign_single_p (access) || accesses.contains (access))
	    return false;
	  accesses.safe_push (access);
	}
    }
  for (gimple *access : accesses)
    if (!access_after_step (gimple_assign_lhs (access))
	== !access_after_step (gimple_assign_rhs1 (access)))
      return false;
  step_in_latch = true;
  return true;
}

void
counter_loop::move_step ()
{
  for (gimple *access : accesses)
    {
      tree ref = access_after_step (gimple_assign_lhs (access));
      if (!ref)
	ref = access_after_step (gimple_assign_rhs1 (access));
      tree offset = TREE_OPERAND (ref, 1);
      TREE_OPERAND (ref, 1)
	= wide_int_to_tree (TREE_TYPE (offset),
			    wi::to_wide (offset) + pointer.step);
      update_stmt (access);
    }
  for (gimple *copy : copies)
    {
      gimple_assign_set_rhs1 (copy, pointer.phi);
      update_stmt (copy);
    }
  reset_debug_uses (SSA_NAME_DEF_STMT (pointer.next));
  gimple_stmt_iterator from = gsi_for_stmt (SSA_NAME_DEF_STMT (pointer.next));
  gimple_stmt_iterator to = gsi_after_labels (loop->latch);
  gsi_move_before (&from, &to);
}

/* Return true if NAME, or a copy of it, is used after the loop.  */

bool
counter_loop::used_after (tree name)
{
  use_operand_p use;
  imm_use_iterator iterator;
  FOR_EACH_IMM_USE_FAST (use, iterator, name)
    {
      gimple *stmt = USE_STMT (use);
      if (is_gimple_debug (stmt))
	continue;
      if (!flow_bb_inside_loop_p (loop, gimple_bb (stmt)))
	return true;
      tree copy = copied_word (stmt);
      if (copy && used_after (copy))
	return true;
    }
  return false;
}

/* Move the step of the pointers that are needed after the loop, when that
   saves a register.  Return true if something has changed.  */

bool
counter_loop::move_steps ()
{
  bool changed = false;
  tests.truncate (0);
  for (gphi_iterator i = gsi_start_phis (loop->header); !gsi_end_p (i);
       gsi_next (&i))
    if (find_variable (i.phi (), &pointer)
	&& used_after (pointer.phi)
	&& scan_step ())
      {
	if (dump_file)
	  {
	    fprintf (dump_file, "loop %d: the step of ", loop->num);
	    print_generic_expr (dump_file, pointer.phi);
	    fprintf (dump_file, " goes to the end\n");
	  }
	move_step ();
	changed = true;
      }
  return changed;
}

bool
counter_loop::run ()
{
  if (!loop->latch || !loop_preheader_edge (loop))
    return false;
  for (gphi_iterator i = gsi_start_phis (loop->header); !gsi_end_p (i);
       gsi_next (&i))
    {
      names.empty ();
      step_in_latch = false;
      tests.truncate (0);
      exits.truncate (0);
      indexes.empty ();
      addresses.truncate (0);
      arrays.truncate (0);
      if (!find_variable (i.phi (), &counter)
	  || !INTEGRAL_TYPE_P (TREE_TYPE (counter.phi))
	  || (counter.step != 1 && counter.step != -1)
	  || done->add (counter.phi)
	  || !scan_counter (counter.phi, false)
	  || !scan_counter (counter.next, true)
	  || (tests.is_empty () && exits.is_empty ())
	  || !find_pointer ()
	  || (tests.is_empty () && !scan_step () && both_alive ()))
	continue;
      expand (pointer.base, &origin);
      add (&origin, counter.base, -size);
      cancel_variables (&origin);
      if (!usable_at (&origin, loop_preheader_edge (loop)->src))
	continue;

      bool only_addresses = exits.is_empty () || scan_uses ();
      if (!only_addresses)
	{
	  /* A few instructions around the loop, for one less in it.  */
	  profile_count count = loop_preheader_edge (loop)->count ();
	  if (!optimize_loop_for_speed_p (loop)
	      || (count.nonzero_p () && loop->header->count.initialized_p ()
		  && loop->header->count.to_sreal_scale (count) < 4))
	    continue;
	}
      if (dump_file)
	{
	  fprintf (dump_file, "loop %d: ", loop->num);
	  print_generic_expr (dump_file, counter.phi);
	  fprintf (dump_file, " is computed from ");
	  print_generic_expr (dump_file, pointer.phi);
	  fprintf (dump_file, only_addresses ? "\n" : ", with a division\n");
	}
      auto_bitmap dead;
      if (only_addresses)
	{
	  for (auto use : arrays)
	    {
	      tree *ref = indexed_array (use.first, use.second, size);
	      tree array = unshare_expr (TREE_OPERAND (*ref, 0));
	      array = build_fold_addr_expr (array);
	      tree pointer_type = build_pointer_type (TREE_TYPE (*ref));
	      gimple_stmt_iterator gsi = gsi_for_stmt (use.first);
	      tree value = place_for (use.second,
				      fold_convert (unsigned_type_node, array),
				      pointer_type);
	      value = force_gimple_operand_gsi (&gsi, value, true, NULL_TREE,
						true, GSI_SAME_STMT);
	      tree alias = reference_alias_ptr_type (*ref);
	      tree mem = build2 (MEM_REF, TREE_TYPE (*ref), value,
				 build_int_cst (alias, 0));
	      TREE_THIS_VOLATILE (mem) = TREE_THIS_VOLATILE (*ref);
	      TREE_SIDE_EFFECTS (mem) = TREE_SIDE_EFFECTS (*ref);
	      *ref = mem;
	      update_stmt (use.first);
	    }
	  for (gimple *stmt : addresses)
	    {
	      tree name = gimple_assign_rhs1 (stmt);
	      tree other = gimple_assign_rhs2 (stmt);
	      if (!indexes.get (name))
		std::swap (name, other);
	      tree value = place_for (name, other,
				      TREE_TYPE (gimple_assign_lhs (stmt)));
	      gimple_stmt_iterator gsi = gsi_for_stmt (stmt);
	      value = force_gimple_operand_gsi (&gsi, value, true, NULL_TREE,
						true, GSI_SAME_STMT);
	      gimple_assign_set_rhs_from_tree (&gsi, value);
	      update_stmt (gsi_stmt (gsi));
	    }
	}
      else
	for (gphi *phi : exits)
	  change_index (phi);
      for (gcond *cond : tests)
	change_test (cond);
      if (step_in_latch)
	move_step ();
      for (auto entry : indexes)
	bitmap_set_bit (dead, SSA_NAME_VERSION (entry.first));
      for (auto entry : names)
	bitmap_set_bit (dead, SSA_NAME_VERSION (entry.first));
      simple_dce_from_worklist (dead);
      gsi_commit_edge_inserts ();
      return true;
    }
  return false;
}

const pass_data pass_data_mips_counters =
{
  GIMPLE_PASS, /* type */
  "mips_counters", /* name */
  OPTGROUP_LOOP, /* optinfo_flags */
  TV_TREE_LOOP_IVOPTS, /* tv_id */
  (PROP_cfg | PROP_ssa), /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  0, /* todo_flags_finish */
};

class pass_mips_counters : public gimple_opt_pass
{
public:
  pass_mips_counters (gcc::context *ctxt)
    : gimple_opt_pass (pass_data_mips_counters, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 1 && flag_ivopts && TARGET_ALLEGREX && !TARGET_MIPS16;
  }
  unsigned int execute (function *) final override;
};

unsigned int
pass_mips_counters::execute (function *fn)
{
  if (number_of_loops (fn) <= 1)
    return 0;
  calculate_dominance_info (CDI_DOMINATORS);
  expansions *cache = NULL;
  hash_set<tree> done;
  bool changed = false;
  enable_ranger (fn);
  for (auto loop : loops_list (fn, LI_ONLY_INNERMOST))
    {
      while (counter_loop (loop, &cache, &done).run ())
	{
	  changed = true;
	  free_affine_expand_cache (&cache);
	  scev_reset ();
	  disable_ranger (fn);
	  enable_ranger (fn);
	}
      if (loop->latch && counter_loop (loop, &cache, &done).move_steps ())
	changed = true;
    }
  disable_ranger (fn);
  free_affine_expand_cache (&cache);
  /* What the loops compute goes out of them through PHIs.  */
  if (changed)
    rewrite_into_loop_closed_ssa (NULL, TODO_update_ssa);
  return 0;
}

/* After the last pass that removes copies, a name of the loop may be used
   after it only because it is a copy of another one into another type:

     P1 = (int *) P;  X = MEM[P1];  if (X ...) goto out;
     ...
     out:  P3 = PHI <P1, ...>

   P and P1 would take two registers, and the loop a move.  This pass makes
   the copy on the way out.  */

const pass_data pass_data_mips_exit_copies =
{
  GIMPLE_PASS, /* type */
  "mips_exit_copies", /* name */
  OPTGROUP_LOOP, /* optinfo_flags */
  TV_TREE_LOOP_IVOPTS, /* tv_id */
  (PROP_cfg | PROP_ssa), /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  0, /* todo_flags_finish */
};

class pass_mips_exit_copies : public gimple_opt_pass
{
public:
  pass_mips_exit_copies (gcc::context *ctxt)
    : gimple_opt_pass (pass_data_mips_exit_copies, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 1 && TARGET_ALLEGREX && !TARGET_MIPS16;
  }
  unsigned int execute (function *) final override;
};

unsigned int
pass_mips_exit_copies::execute (function *fn)
{
  if (!loops_for_fn (fn) || number_of_loops (fn) <= 1)
    return 0;
  basic_block bb;
  FOR_EACH_BB_FN (bb, fn)
    for (gphi_iterator i = gsi_start_phis (bb); !gsi_end_p (i); gsi_next (&i))
      for (unsigned j = 0; j < gimple_phi_num_args (i.phi ()); ++j)
	{
	  tree arg = gimple_phi_arg_def (i.phi (), j);
	  edge e = gimple_phi_arg_edge (i.phi (), j);
	  if (TREE_CODE (arg) != SSA_NAME
	      || (e->flags & EDGE_COMPLEX)
	      || SSA_NAME_OCCURS_IN_ABNORMAL_PHI (arg))
	    continue;
	  gimple *def = SSA_NAME_DEF_STMT (arg);
	  if (!gimple_bb (def)
	      || !loop_outer (gimple_bb (def)->loop_father)
	      || flow_bb_inside_loop_p (gimple_bb (def)->loop_father, e->dest)
	      || !copied_word (def))
	    continue;
	  tree from = gimple_assign_rhs1 (def);
	  if (TREE_CODE (from) != SSA_NAME
	      || SSA_NAME_OCCURS_IN_ABNORMAL_PHI (from)
	      || gimple_code (SSA_NAME_DEF_STMT (from)) != GIMPLE_PHI)
	    continue;
	  tree copy = copy_ssa_name (arg);
	  gsi_insert_on_edge (e, gimple_build_assign (copy, NOP_EXPR, from));
	  SET_PHI_ARG_DEF (i.phi (), j, copy);
	}
  gsi_commit_edge_inserts ();
  return 0;
}

} // anon namespace

gimple_opt_pass *
make_pass_mips_counters (gcc::context *ctxt)
{
  return new pass_mips_counters (ctxt);
}

gimple_opt_pass *
make_pass_mips_exit_copies (gcc::context *ctxt)
{
  return new pass_mips_exit_copies (ctxt);
}
