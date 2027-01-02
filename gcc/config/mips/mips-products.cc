/* The order of the operands of integer products, for the PSP's Allegrex.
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

/* The multiplier of the Allegrex looks at the size of its second operand, rt:
   the result comes after 3 cycles if it has 8 bits, 4 cycles for 16 bits, 5
   for 24 and 6 beyond, for the absolute value of signed numbers.  The first
   one never counts.  So the smaller number goes second.

   A first pass, on GIMPLE, knows the values that variables may have.  But the
   expander puts constants second, which is wrong for a small number times a
   large constant, as in a division by a constant, and may also exchange the
   operands to need fewer registers.  A second pass, on RTL, corrects what it
   can see from the instructions that compute the operands.  */

#define IN_TARGET_CODE 1

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "target.h"
#include "rtl.h"
#include "tree.h"
#include "gimple.h"
#include "df.h"
#include "memmodel.h"
#include "tm_p.h"
#include "ssa.h"
#include "insn-config.h"
#include "regs.h"
#include "recog.h"
#include "rtlanal.h"
#include "rtl-iter.h"
#include "gimple-iterator.h"
#include "gimple-range.h"
#include "gimple-pretty-print.h"
#include "tree-pass.h"
#include "context.h"

namespace {

/* The cycles after the third one that a product by a number of VALUE, without
   its sign, takes.  */

static int
more_cycles (const widest_int &value)
{
  return (wi::leu_p (value, 0xff) ? 0
	  : wi::leu_p (value, 0xffff) ? 1
	  : wi::leu_p (value, 0xffffff) ? 2 : 3);
}

/* The same for OP, an operand of STMT.  */

static int
more_cycles (tree op, gimple *stmt)
{
  int_range_max r;
  tree type = TREE_TYPE (op);
  if (!get_range_query (cfun)->range_of_expr (r, op, stmt)
      || r.undefined_p () || r.varying_p ())
    r.set_varying (type);
  widest_int low = widest_int::from (r.lower_bound (), TYPE_SIGN (type));
  widest_int high = widest_int::from (r.upper_bound (), TYPE_SIGN (type));
  return more_cycles (wi::smax (wi::abs (low), wi::abs (high)));
}

const pass_data pass_data_mips_products =
{
  GIMPLE_PASS, /* type */
  "mips_products", /* name */
  OPTGROUP_NONE, /* optinfo_flags */
  TV_MACH_DEP, /* tv_id */
  (PROP_cfg | PROP_ssa), /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  0, /* todo_flags_finish */
};

class pass_mips_products : public gimple_opt_pass
{
public:
  pass_mips_products (gcc::context *ctxt)
    : gimple_opt_pass (pass_data_mips_products, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 0 && TARGET_ALLEGREX && !TARGET_MIPS16;
  }
  unsigned int execute (function *) final override;
};

unsigned int
pass_mips_products::execute (function *fn)
{
  calculate_dominance_info (CDI_DOMINATORS);
  enable_ranger (fn);
  basic_block bb;
  FOR_EACH_BB_FN (bb, fn)
    for (gimple_stmt_iterator gsi = gsi_start_bb (bb); !gsi_end_p (gsi);
	 gsi_next (&gsi))
      {
	gassign *stmt = dyn_cast<gassign *> (gsi_stmt (gsi));
	if (!stmt)
	  continue;
	switch (gimple_assign_rhs_code (stmt))
	  {
	  case MULT_EXPR: case MULT_HIGHPART_EXPR: case WIDEN_MULT_EXPR:
	  case WIDEN_MULT_PLUS_EXPR: case WIDEN_MULT_MINUS_EXPR:
	    break;
	  default:
	    continue;
	  }
	tree a = gimple_assign_rhs1 (stmt), b = gimple_assign_rhs2 (stmt);
	if (TREE_CODE (a) != SSA_NAME
	    || TREE_CODE (b) != SSA_NAME
	    || !INTEGRAL_TYPE_P (TREE_TYPE (a))
	    || TYPE_PRECISION (TREE_TYPE (a)) > 32
	    || !types_compatible_p (TREE_TYPE (a), TREE_TYPE (b))
	    || more_cycles (a, stmt) >= more_cycles (b, stmt))
	  continue;
	if (dump_file)
	  {
	    fprintf (dump_file, "The smaller number goes second: ");
	    print_gimple_stmt (dump_file, stmt, 0);
	  }
	gimple_assign_set_rhs1 (stmt, b);
	gimple_assign_set_rhs2 (stmt, a);
	update_stmt (stmt);
      }
  disable_ranger (fn);
  return 0;
}

/* The value that sets pseudo REG, if there is only one.  */

static rtx
source_of (const_rtx reg)
{
  if (!REG_P (reg)
      || HARD_REGISTER_P (reg)
      || DF_REG_DEF_COUNT (REGNO (reg)) != 1)
    return NULL_RTX;
  df_ref def = DF_REG_DEF_CHAIN (REGNO (reg));
  if (DF_REF_IS_ARTIFICIAL (def))
    return NULL_RTX;
  rtx set = single_set (DF_REF_INSN (def));
  return set && rtx_equal_p (SET_DEST (set), reg) ? SET_SRC (set) : NULL_RTX;
}

/* The largest value that X, of mode SImode, may have as an unsigned number.
   Look at DEPTH more instructions at most.  */

static unsigned HOST_WIDE_INT
largest_value (rtx x, int depth)
{
  const unsigned HOST_WIDE_INT all = 0xffffffff;
  if (CONST_INT_P (x))
    return UINTVAL (x) & all;
  if (GET_MODE (x) != SImode)
    return all;
  if (REG_P (x))
    {
      rtx source = depth > 0 ? source_of (x) : NULL_RTX;
      return source ? largest_value (source, depth - 1) : all;
    }
  unsigned HOST_WIDE_INT value = nonzero_bits (x, SImode) & all, a, b;
  switch (GET_CODE (x))
    {
    case AND:
      a = largest_value (XEXP (x, 0), depth);
      b = largest_value (XEXP (x, 1), depth);
      return MIN (value, MIN (a, b));
    case IOR:
    case XOR:
      a = largest_value (XEXP (x, 0), depth);
      b = largest_value (XEXP (x, 1), depth);
      if ((a | b) == 0)
	return 0;
      return MIN (value, (HOST_WIDE_INT_1U << (floor_log2 (a | b) + 1)) - 1);
    case PLUS:
      a = largest_value (XEXP (x, 0), depth);
      b = largest_value (XEXP (x, 1), depth);
      return a + b <= all ? MIN (value, a + b) : value;
    case ASHIFT:
    case LSHIFTRT:
      if (!CONST_INT_P (XEXP (x, 1)) || !IN_RANGE (INTVAL (XEXP (x, 1)), 0, 31))
	return value;
      a = largest_value (XEXP (x, 0), depth);
      if (GET_CODE (x) == LSHIFTRT)
	return MIN (value, a >> INTVAL (XEXP (x, 1)));
      a <<= INTVAL (XEXP (x, 1));
      return a <= all ? MIN (value, a) : value;
    default:
      return value;
    }
}

/* The cycles after the third one that a product by register REG takes.  */

static int
more_cycles (rtx reg, bool signed_p)
{
  rtx x = reg;
  for (int depth = 0; depth < 5 && REG_P (x); ++depth)
    {
      rtx source = source_of (x);
      if (!source)
	break;
      x = source;
    }
  if (signed_p && CONST_INT_P (x))
    return more_cycles (absu_hwi (INTVAL (x)));
  unsigned HOST_WIDE_INT value = largest_value (reg, 5);
  if (!signed_p || value <= 0x7fffffff)
    return more_cycles (value);
  if (GET_MODE (x) != SImode)
    return 3;
  return more_cycles (HOST_WIDE_INT_1U
		      << (32 - num_sign_bit_copies (x, SImode)));
}

/* Change the order of the product in INSN, if there is one and its first
   operand is the smaller one.  */

static void
order_product (rtx_insn *insn)
{
  rtx product = NULL_RTX;
  subrtx_iterator::array_type array;
  FOR_EACH_SUBRTX (iter, array, PATTERN (insn), ALL)
    if (GET_CODE (*iter) == MULT)
      {
	if (product)
	  return;
	product = const_cast<rtx> (*iter);
      }
  if (!product)
    return;
  rtx a = XEXP (product, 0), b = XEXP (product, 1);
  rtx a_reg = a, b_reg = b;
  bool signed_p = true;
  if (GET_MODE (product) == DImode && GET_CODE (a) == GET_CODE (b)
      && (GET_CODE (a) == SIGN_EXTEND || GET_CODE (a) == ZERO_EXTEND))
    {
      signed_p = GET_CODE (a) == SIGN_EXTEND;
      a_reg = XEXP (a, 0), b_reg = XEXP (b, 0);
    }
  if (!REG_P (a_reg) || !REG_P (b_reg)
      || GET_MODE (a_reg) != SImode || GET_MODE (b_reg) != SImode)
    return;
  if (more_cycles (a_reg, signed_p) >= more_cycles (b_reg, signed_p))
    return;
  validate_change (insn, &XEXP (product, 0), b, true);
  validate_change (insn, &XEXP (product, 1), a, true);
  if (apply_change_group () && dump_file)
    fprintf (dump_file, "Insn %d: the smaller number goes second.\n",
	     INSN_UID (insn));
}

const pass_data pass_data_mips_late_products =
{
  RTL_PASS, /* type */
  "mips_late_products", /* name */
  OPTGROUP_NONE, /* optinfo_flags */
  TV_MACH_DEP, /* tv_id */
  0, /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  TODO_df_finish, /* todo_flags_finish */
};

class pass_mips_late_products : public rtl_opt_pass
{
public:
  pass_mips_late_products (gcc::context *ctxt)
    : rtl_opt_pass (pass_data_mips_late_products, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 0 && TARGET_ALLEGREX && !TARGET_MIPS16;
  }
  unsigned int execute (function *) final override;
};

unsigned int
pass_mips_late_products::execute (function *fn)
{
  df_analyze ();
  basic_block bb;
  rtx_insn *insn;
  FOR_EACH_BB_FN (bb, fn)
    FOR_BB_INSNS (bb, insn)
      if (NONJUMP_INSN_P (insn))
	order_product (insn);
  return 0;
}

} // anon namespace

gimple_opt_pass *
make_pass_mips_products (gcc::context *ctxt)
{
  return new pass_mips_products (ctxt);
}

rtl_opt_pass *
make_pass_mips_late_products (gcc::context *ctxt)
{
  return new pass_mips_late_products (ctxt);
}
