/* Assembly of bit fields with "ins", for the PSP's Allegrex.
   Copyright (C) 2026 hlide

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

/* The combiner sees at most four instructions at a time, and it drops a mask
   once it knows that the bits are zero, so it can't turn

     (r & 255) | (g & 255) << 8 | (b & 255) << 16

   into insertions.  This pass takes a whole tree of ORs, finds from which
   register each bit comes, and writes the tree again:

     andi t,r,255;  ins t,g,8,8;  ins t,b,16,8

   It runs after the combiner, and changes a tree only when that saves
   instructions.  */

#define IN_TARGET_CODE 1

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "target.h"
#include "rtl.h"
#include "tree.h"
#include "df.h"
#include "memmodel.h"
#include "tm_p.h"
#include "insn-config.h"
#include "regs.h"
#include "optabs.h"
#include "cfgrtl.h"
#include "emit-rtl.h"
#include "recog.h"
#include "insn-attr.h"
#include "explow.h"
#include "expr.h"
#include "tree-pass.h"
#include "context.h"

namespace {

/* The bits MASK of the result are those of REG, shifted left by SHIFT, or
   right if SHIFT is negative.  */
struct field
{
  rtx reg;
  int shift;
  uint32_t mask;
};

/* A tree of ORs.  */
struct field_tree
{
  rtx_insn *root;
  auto_vec<field, 8> fields;
  uint32_t constant;
  /* The instructions of the tree, apart from the root.  */
  auto_vec<rtx_insn *, 16> insns;
  /* How many instructions they are, the root included.  */
  int cost;
};

const unsigned int max_fields = 8;

/* The bits of a result that a register shifted by SHIFT can set.  */

static uint32_t
shifted_mask (uint32_t mask, int shift)
{
  if (shift <= -32 || shift >= 32)
    return 0;
  return shift >= 0 ? mask << shift : mask >> -shift;
}

/* Return true if MASK is a run of ones, and set *POS and *LEN to it.  */

static bool
run_p (uint32_t mask, int *pos, int *len)
{
  if (mask == 0)
    return false;
  *pos = ctz_hwi (mask);
  *len = popcount_hwi (mask);
  return *len == 32 || (mask >> *pos) == (1U << *len) - 1;
}

/* If REG has a single definition, return it.  */

static rtx_insn *
single_def (rtx reg)
{
  unsigned int regno = REGNO (reg);
  if (HARD_REGISTER_P (reg) || DF_REG_DEF_COUNT (regno) != 1)
    return NULL;
  df_ref def = DF_REG_DEF_CHAIN (regno);
  if (DF_REF_IS_ARTIFICIAL (def)
      || DF_REF_FLAGS_IS_SET (def, DF_REF_PARTIAL | DF_REF_CONDITIONAL
				   | DF_REF_MAY_CLOBBER | DF_REF_MUST_CLOBBER))
    return NULL;
  return DF_REF_INSN (def);
}

/* Return the number of uses of REG, apart from debugging ones.  */

static int
count_uses (rtx reg)
{
  int n = 0;
  for (df_ref use = DF_REG_USE_CHAIN (REGNO (reg)); use;
       use = DF_REF_NEXT_REG (use))
    if (DF_REF_IS_ARTIFICIAL (use) || NONDEBUG_INSN_P (DF_REF_INSN (use)))
      n++;
  return n;
}

/* If X is a constant, or a register that only ever holds one, store the
   constant in *VALUE and return true.  */

static bool
constant_p (rtx x, uint32_t *value)
{
  if (REG_P (x) && GET_MODE (x) == SImode)
    {
      rtx_insn *insn = single_def (x);
      rtx set = insn ? single_set (insn) : NULL_RTX;
      if (!set || !rtx_equal_p (SET_DEST (set), x))
	return false;
      rtx note = find_reg_equal_equiv_note (insn);
      x = note ? XEXP (note, 0) : SET_SRC (set);
    }
  if (!CONST_INT_P (x))
    return false;
  *value = UINTVAL (x);
  return true;
}

/* The bits that REG can have, from its definition.  */

static uint32_t
possible_bits (rtx reg)
{
  rtx_insn *insn = single_def (reg);
  rtx set = insn ? single_set (insn) : NULL_RTX;
  if (!set || !rtx_equal_p (SET_DEST (set), reg))
    return ~0U;
  rtx src = SET_SRC (set);
  switch (GET_CODE (src))
    {
    case ZERO_EXTEND:
      if (is_a<scalar_int_mode> (GET_MODE (XEXP (src, 0))))
	return GET_MODE_MASK (GET_MODE (XEXP (src, 0)));
      break;
    case AND:
      if (CONST_INT_P (XEXP (src, 1)))
	return UINTVAL (XEXP (src, 1));
      break;
    case ZERO_EXTRACT:
      if (CONST_INT_P (XEXP (src, 1)) && INTVAL (XEXP (src, 1)) < 32)
	return (1U << INTVAL (XEXP (src, 1))) - 1;
      break;
    case LSHIFTRT:
      if (CONST_INT_P (XEXP (src, 1)))
	return shifted_mask (~0U, -INTVAL (XEXP (src, 1)));
      break;
    case ASHIFT:
      if (CONST_INT_P (XEXP (src, 1)))
	return shifted_mask (~0U, INTVAL (XEXP (src, 1)));
      break;
    default:
      if (COMPARISON_P (src))
	return 1;
      break;
    }
  return ~0U;
}

static bool add_value (field_tree &, rtx_insn *, rtx, int, uint32_t);

/* TREE uses the constant VALUE, which is in register X.  Its instructions
   go away if nothing else uses it.  */

static void
count_constant (field_tree &tree, rtx x, uint32_t value)
{
  if (REG_P (x) && count_uses (x) == 1)
    tree.cost += mips_const_insns (gen_int_mode (value, SImode));
}

/* Add the bits MASK of REG shifted by SHIFT to TREE.  INSN uses REG.  */

static bool
add_reg (field_tree &tree, rtx_insn *insn, rtx reg, int shift, uint32_t mask)
{
  if (HARD_REGISTER_P (reg))
    return false;
  mask &= shifted_mask (possible_bits (reg), shift);
  if (mask == 0)
    return true;

  /* Look into the definition of REG, if it has no other use.  */
  rtx_insn *def = single_def (reg);
  rtx set = def ? single_set (def) : NULL_RTX;
  if (set
      && BLOCK_FOR_INSN (def) == BLOCK_FOR_INSN (insn)
      && rtx_equal_p (SET_DEST (set), reg)
      && !multiple_sets (def)
      && count_uses (reg) == 1)
    {
      unsigned int nfields = tree.fields.length ();
      unsigned int ninsns = tree.insns.length ();
      uint32_t constant = tree.constant;
      int cost = tree.cost;
      auto_vec<field, 8> saved;
      saved.safe_splice (tree.fields);
      tree.insns.safe_push (def);
      tree.cost += get_attr_insn_count (def);
      if (add_value (tree, def, SET_SRC (set), shift, mask))
	return true;
      tree.fields.truncate (0);
      tree.fields.safe_splice (saved);
      gcc_checking_assert (tree.fields.length () == nfields);
      tree.insns.truncate (ninsns);
      tree.constant = constant;
      tree.cost = cost;
    }

  /* The instructions of the tree go to the place of the root, so REG must
     still have its value there.  */
  if (DF_REG_DEF_COUNT (REGNO (reg)) != 1
      && reg_set_between_p (reg, insn, tree.root))
    return false;

  for (field &f : tree.fields)
    if (REGNO (f.reg) == REGNO (reg) && f.shift == shift)
      {
	if (f.mask & mask)
	  return false;
	f.mask |= mask;
	return true;
      }
  if (tree.fields.length () == max_fields)
    return false;
  field f = { reg, shift, mask };
  tree.fields.safe_push (f);
  return true;
}

/* Add the bits MASK of X, an operand of INSN, shifted by SHIFT to TREE.
   Return false if X isn't made of fields.  */

static bool
add_value (field_tree &tree, rtx_insn *insn, rtx x, int shift, uint32_t mask)
{
  /* The bits that come from a bit of X.  */
  mask &= shifted_mask (~0U, shift);
  switch (GET_CODE (x))
    {
    case REG:
    case CONST_INT:
      {
	uint32_t value;
	if (!constant_p (x, &value))
	  return GET_MODE (x) == SImode && add_reg (tree, insn, x, shift, mask);
	count_constant (tree, x, value);
	value = shifted_mask (value, shift) & mask;
	if (tree.constant & value)
	  return false;
	tree.constant |= value;
	return true;
      }

    case IOR:
    case XOR:
    case PLUS:
      /* The caller checks that the fields don't overlap, which makes the
	 three the same.  */
      return (GET_MODE (x) == SImode
	      && add_value (tree, insn, XEXP (x, 0), shift, mask)
	      && add_value (tree, insn, XEXP (x, 1), shift, mask));

    case AND:
      {
	uint32_t value;
	if (GET_MODE (x) != SImode || !constant_p (XEXP (x, 1), &value))
	  return false;
	count_constant (tree, XEXP (x, 1), value);
	return add_value (tree, insn, XEXP (x, 0), shift,
			  mask & shifted_mask (value, shift));
      }

    case ASHIFT:
    case LSHIFTRT:
      {
	if (GET_MODE (x) != SImode
	    || !CONST_INT_P (XEXP (x, 1))
	    || !IN_RANGE (INTVAL (XEXP (x, 1)), 0, 31))
	  return false;
	int n = INTVAL (XEXP (x, 1));
	if (GET_CODE (x) == LSHIFTRT)
	  n = -n;
	return add_value (tree, insn, XEXP (x, 0), shift + n,
			  mask & shifted_mask (shifted_mask (~0U, n), shift));
      }

    case ZERO_EXTRACT:
      {
	if (GET_MODE (x) != SImode
	    || !CONST_INT_P (XEXP (x, 1))
	    || !CONST_INT_P (XEXP (x, 2))
	    || !IN_RANGE (INTVAL (XEXP (x, 1)), 1, 31)
	    || GET_MODE (XEXP (x, 0)) != SImode)
	  return false;
	uint32_t bits = (1U << INTVAL (XEXP (x, 1))) - 1;
	return add_value (tree, insn, XEXP (x, 0),
			  shift - (int) INTVAL (XEXP (x, 2)),
			  mask & shifted_mask (bits, shift));
      }

    case ZERO_EXTEND:
      {
	rtx y = XEXP (x, 0);
	if (GET_MODE (x) != SImode
	    || !SUBREG_P (y)
	    || GET_MODE (SUBREG_REG (y)) != SImode
	    || !REG_P (SUBREG_REG (y))
	    || !subreg_lowpart_p (y))
	  return false;
	return add_value (tree, insn, SUBREG_REG (y), shift,
			  mask & shifted_mask (GET_MODE_MASK (GET_MODE (y)),
					       shift));
      }

    default:
      return false;
    }
}

/* The number of instructions of X & MASK.  */

static int
and_cost (uint32_t mask)
{
  int pos, len;
  if (mask == ~0U)
    return 0;
  if (mask <= 0xffff
      || (run_p (mask, &pos, &len) && pos == 0)
      || run_p (~mask, &pos, &len))
    return 1;
  return 1 + mips_const_insns (gen_int_mode (mask, SImode));
}

/* The number of instructions that compute F alone, with a zero in the other
   bits, or with anything in those of FREE.  */

static int
alone_cost (const field &f, uint32_t free)
{
  uint32_t all = shifted_mask (~0U, f.shift);
  int shift_cost = f.shift != 0;
  if (((all & ~f.mask) & ~free) == 0)
    return shift_cost;
  int pos, len;
  /* "ext".  */
  if (f.shift < 0 && run_p (f.mask, &pos, &len) && pos == 0)
    return 1;
  /* "ext" and "sll".  */
  if (f.shift > 0 && run_p (f.mask, &pos, &len) && pos == f.shift)
    return 2;
  return shift_cost + and_cost (f.mask);
}

/* The number of instructions that insert F, or 0 if "ins" can't.  */

static int
insert_cost (const field &f)
{
  int pos, len;
  if (!run_p (f.mask, &pos, &len) || len == 32)
    return 0;
  return pos == f.shift ? 1 : 2;
}

/* Return X & MASK in a new register.  The expander puts some masks in a
   register, though "ins" can clear the bits.  */

static rtx
emit_and (rtx x, uint32_t mask)
{
  rtx value = gen_int_mode (mask, SImode);
  if (!and_operand (value, SImode))
    value = force_reg (SImode, value);
  rtx y = gen_reg_rtx (SImode);
  emit_insn (gen_rtx_SET (y, gen_rtx_AND (SImode, x, value)));
  return y;
}

/* Emit the computation that alone_cost counts.  */

static rtx
emit_alone (const field &f, uint32_t free)
{
  uint32_t all = shifted_mask (~0U, f.shift);
  bool mask_p = ((all & ~f.mask) & ~free) != 0;
  int pos, len;
  rtx x = f.reg;
  if (mask_p && f.shift < 0 && run_p (f.mask, &pos, &len) && pos == 0)
    {
      rtx y = gen_reg_rtx (SImode);
      emit_insn (gen_rtx_SET (y, gen_rtx_ZERO_EXTRACT (SImode, x,
						       GEN_INT (len),
						       GEN_INT (-f.shift))));
      return y;
    }
  if (mask_p && f.shift > 0 && run_p (f.mask, &pos, &len) && pos == f.shift)
    {
      x = emit_and (x, f.mask >> pos);
      mask_p = false;
    }
  if (x && f.shift != 0)
    x = expand_simple_binop (SImode, f.shift > 0 ? ASHIFT : LSHIFTRT, x,
			     GEN_INT (abs (f.shift)), NULL_RTX, 1,
			     OPTAB_DIRECT);
  if (x && mask_p)
    x = emit_and (x, f.mask);
  return x;
}

/* Emit the insertion of F into register X.  */

static void
emit_insertion (rtx x, const field &f)
{
  int pos, len;
  bool ok = run_p (f.mask, &pos, &len);
  gcc_assert (ok);
  rtx src = f.reg;
  if (pos != f.shift)
    src = expand_simple_binop (SImode, LSHIFTRT, src, GEN_INT (pos - f.shift),
			       NULL_RTX, 1, OPTAB_DIRECT);
  rtx old = gen_rtx_AND (SImode, x, gen_int_mode (~f.mask, SImode));
  if (pos != 0)
    src = gen_rtx_ASHIFT (SImode, src, GEN_INT (pos));
  if (pos + len != 32)
    src = gen_rtx_AND (SImode, src, gen_int_mode (f.mask, SImode));
  emit_insn (gen_rtx_SET (x, gen_rtx_IOR (SImode, old, src)));
}

/* The debugging information can't use the result of INSN any more.  */

static void
forget_debug_uses (rtx_insn *insn)
{
  df_ref def, use, next;
  FOR_EACH_INSN_DEF (def, insn)
    for (use = DF_REG_USE_CHAIN (DF_REF_REGNO (def)); use; use = next)
      {
	next = DF_REF_NEXT_REG (use);
	if (DF_REF_IS_ARTIFICIAL (use) || !DEBUG_INSN_P (DF_REF_INSN (use)))
	  continue;
	rtx_insn *debug = DF_REF_INSN (use);
	INSN_VAR_LOCATION_LOC (debug) = gen_rtx_UNKNOWN_VAR_LOC ();
	df_insn_rescan_debug_internal (debug);
	/* All the uses of DEBUG are gone.  */
	next = DF_REG_USE_CHAIN (DF_REF_REGNO (def));
      }
}

/* Write the tree of ORs that ends with INSN again, if that is better.  */

static bool
assemble_fields (rtx_insn *insn)
{
  rtx set = single_set (insn);
  if (!set
      || !REG_P (SET_DEST (set))
      || (HARD_REGISTER_P (SET_DEST (set))
	  && !GP_REG_P (REGNO (SET_DEST (set))))
      || GET_MODE (SET_DEST (set)) != SImode
      || (GET_CODE (SET_SRC (set)) != IOR
	  && GET_CODE (SET_SRC (set)) != XOR
	  && GET_CODE (SET_SRC (set)) != PLUS)
      || multiple_sets (insn))
    return false;

  field_tree tree;
  tree.root = insn;
  tree.constant = 0;
  tree.cost = get_attr_insn_count (insn);
  if (!add_value (tree, insn, SET_SRC (set), 0, ~0U)
      || tree.fields.length () + (tree.constant != 0) < 2)
    return false;
  uint32_t used = tree.constant;
  for (field &f : tree.fields)
    {
      if (used & f.mask)
	return false;
      used |= f.mask;
    }

  /* Choose what to start from: a field, or the constant (BASE == -1).  The
     others are inserted, or added with OR when that isn't possible.  */
  int best_cost = tree.cost, best = -2;
  uint32_t best_free = 0;
  for (int base = -1; base < (int) tree.fields.length (); base++)
    {
      if (base < 0 && tree.constant == 0)
	continue;
      uint32_t inserted = 0;
      int cost = 0;
      for (int i = 0; i < (int) tree.fields.length (); i++)
	if (i != base)
	  {
	    const field &f = tree.fields[i];
	    int c = insert_cost (f);
	    if (c)
	      inserted |= f.mask;
	    else
	      c = 1 + alone_cost (f, 0);
	    cost += c;
	  }
      if (base < 0)
	cost += mips_const_insns (gen_int_mode (tree.constant, SImode));
      else
	{
	  const field &f = tree.fields[base];
	  cost += alone_cost (f, inserted);
	  /* An insertion destroys the register that it changes.  */
	  if (f.shift == 0 && (shifted_mask (~0U, 0) & ~f.mask & ~inserted) == 0
	      && count_uses (f.reg) > 1)
	    cost++;
	  if (tree.constant)
	    cost += (tree.constant <= 0xffff ? 1
		     : 1 + mips_const_insns (gen_int_mode (tree.constant,
							   SImode)));
	}
      if (cost < best_cost)
	{
	  best_cost = cost;
	  best = base;
	  best_free = inserted;
	}
    }
  if (best == -2)
    return false;

  start_sequence ();
  rtx x;
  if (best < 0)
    x = force_reg (SImode, gen_int_mode (tree.constant, SImode));
  else
    x = emit_alone (tree.fields[best], best_free);
  for (int i = 0; i < (int) tree.fields.length () && x; i++)
    if (i != best && insert_cost (tree.fields[i]) == 0)
      {
	rtx y = emit_alone (tree.fields[i], 0);
	x = y ? expand_simple_binop (SImode, IOR, x, y, NULL_RTX, 1,
				     OPTAB_DIRECT) : NULL_RTX;
      }
  if (x && best >= 0 && tree.constant)
    {
      rtx c = gen_int_mode (tree.constant, SImode);
      if (tree.constant > 0xffff)
	c = force_reg (SImode, c);
      x = expand_simple_binop (SImode, IOR, x, c, NULL_RTX, 1, OPTAB_DIRECT);
    }
  if (x)
    {
      /* A single register for all the insertions, so that the allocator can
	 choose that of the result.  */
      rtx y = gen_reg_rtx (SImode);
      emit_move_insn (y, x);
      x = y;
      for (int i = 0; i < (int) tree.fields.length (); i++)
	if (i != best && insert_cost (tree.fields[i]) != 0)
	  emit_insertion (x, tree.fields[i]);
    }
  rtx_insn *seq = end_sequence ();
  if (!x)
    return false;
  /* Count what was written, without the copies, which the allocator removes.
     If it were not better than the tree, the caller would find it again and
     never end.  */
  int cost = 0;
  for (rtx_insn *i = seq; i; i = NEXT_INSN (i))
    {
      if (recog_memoized (i) < 0)
	return false;
      rtx i_set = single_set (i);
      if (!i_set || !REG_P (SET_SRC (i_set)))
	cost += get_attr_insn_count (i);
    }
  if (cost >= tree.cost)
    return false;

  if (dump_file)
    {
      fprintf (dump_file, "\nInsn %d: %d instructions become %d:",
	       INSN_UID (insn), tree.cost, cost);
      for (field &f : tree.fields)
	fprintf (dump_file, " r%d<<%d&%#x", REGNO (f.reg), f.shift, f.mask);
      fprintf (dump_file, " %#x\n", tree.constant);
    }

  emit_insn_before_setloc (seq, insn, INSN_LOCATION (insn));
  emit_insn_before_setloc (gen_rtx_SET (SET_DEST (set), x), insn,
			   INSN_LOCATION (insn));
  for (rtx_insn *i : tree.insns)
    {
      forget_debug_uses (i);
      delete_insn (i);
    }
  delete_insn (insn);
  return true;
}

const pass_data pass_data_mips_fields =
{
  RTL_PASS, /* type */
  "mips_fields", /* name */
  OPTGROUP_NONE, /* optinfo_flags */
  TV_MACH_DEP, /* tv_id */
  0, /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  TODO_df_finish, /* todo_flags_finish */
};

class pass_mips_fields : public rtl_opt_pass
{
public:
  pass_mips_fields (gcc::context *ctxt)
    : rtl_opt_pass (pass_data_mips_fields, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 0 && TARGET_ALLEGREX && !TARGET_MIPS16;
  }
  unsigned int execute (function *) final override;
};

unsigned int
pass_mips_fields::execute (function *fn)
{
  df_analyze ();
  basic_block bb;
  FOR_EACH_BB_FN (bb, fn)
    {
      /* From the last instruction, to see the whole trees first.  */
      rtx_insn *insn = BB_END (bb);
      while (insn != BB_HEAD (bb))
	{
	  rtx_insn *next = NEXT_INSN (insn);
	  if (NONDEBUG_INSN_P (insn)
	      && NONJUMP_INSN_P (insn)
	      && assemble_fields (insn))
	    insn = next ? PREV_INSN (next) : get_last_insn ();
	  insn = PREV_INSN (insn);
	}
    }
  return 0;
}

} // anon namespace

rtl_opt_pass *
make_pass_mips_fields (gcc::context *ctxt)
{
  return new pass_mips_fields (ctxt);
}
