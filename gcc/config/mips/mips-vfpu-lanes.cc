/* Lanes of the VFPU's vectors: the passes that choose how to fill them.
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

/* The first pass, vfpu_lanes, runs early:

   1. It finds which lanes of each vector have a use.  The others needn't be
      written: the instructions on triplets don't read the fourth one.

   2. The expanders leave a vector made of four numbers as a single
      instruction.  This pass looks where the numbers come from.  A prefix can
      take lanes of one register in any order, change their signs and put some
      constants between them, so { a[1], -a[0], 0, a[3] } is one copy.  The
      rest are moves of lanes.

   3. The FPU can't change the sign of a NaN, so GCC does it with integers.
      The VFPU can, and does it for the numbers that it has or wants.

   4. A sum, a difference or a product between two instructions of the VFPU is
      computed there, if that saves the way through the FPU.

   5. A comparison of a number that the VFPU has computed is made there, if the
      result is the same.  The VFPU takes denormals for zeros, but it never
      computes any.

   The second pass, vfpu_columns, runs just before the register allocator.  A
   vector that becomes the column of a matrix is computed in that column.  */

#define IN_TARGET_CODE 1

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "target.h"
#include "rtl.h"
#include "tree.h"
#include "df.h"
#include "dce.h"
#include "memmodel.h"
#include "tm_p.h"
#include "insn-config.h"
#include "regs.h"
#include "optabs.h"
#include "cfgrtl.h"
#include "dominance.h"
#include "emit-rtl.h"
#include "recog.h"
#include "insn-attr.h"
#include "explow.h"
#include "expr.h"
#include "real.h"
#include "rtl-iter.h"
#include "tree-pass.h"
#include "context.h"

namespace {

/* Return the number of lanes of MODE, if registers of that mode are quads or
   matrices of the VFPU, otherwise 0.  */

static int
lanes_of (machine_mode mode)
{
  if (mode == V4SFmode || mode == V4SImode)
    return 4;
  if (mode == V16SFmode || mode == V16SImode)
    return 16;
  return 0;
}

/* If X is a pseudo with lanes, or some lanes of one, return that pseudo and
   set *FIRST to the number of the first lane.  Otherwise return null.  */

static rtx
vector_of (rtx x, int *first)
{
  *first = 0;
  if (SUBREG_P (x))
    {
      if (paradoxical_subreg_p (x)
	  || GET_MODE_SIZE (GET_MODE (x)) < 4)
	return NULL_RTX;
      *first = SUBREG_BYTE (x) / 4;
      x = SUBREG_REG (x);
    }
  if (REG_P (x) && !HARD_REGISTER_P (x) && lanes_of (GET_MODE (x)))
    return x;
  return NULL_RTX;
}

/* Return the single instruction that sets pseudo REG, all of it.  */

static rtx_insn *
single_def (rtx reg)
{
  unsigned int regno = REGNO (reg);
  if (HARD_REGISTER_P (reg) || DF_REG_DEF_COUNT (regno) != 1)
    return NULL;
  df_ref def = DF_REG_DEF_CHAIN (regno);
  if (DF_REF_IS_ARTIFICIAL (def))
    return NULL;
  rtx_insn *insn = DF_REF_INSN (def);
  if (GET_CODE (PATTERN (insn)) != SET
      || !rtx_equal_p (SET_DEST (PATTERN (insn)), reg))
    return NULL;
  return insn;
}

/* The debugging information can't use REG any more.  */

static void
forget_debug_uses (rtx reg)
{
  auto_vec<rtx_insn *, 8> insns;
  for (df_ref use = DF_REG_USE_CHAIN (REGNO (reg)); use;
       use = DF_REF_NEXT_REG (use))
    if (!DF_REF_IS_ARTIFICIAL (use)
	&& DEBUG_BIND_INSN_P (DF_REF_INSN (use))
	&& !insns.contains (DF_REF_INSN (use)))
      insns.safe_push (DF_REF_INSN (use));
  for (rtx_insn *insn : insns)
    {
      INSN_VAR_LOCATION_LOC (insn) = gen_rtx_UNKNOWN_VAR_LOC ();
      df_insn_rescan (insn);
    }
}

/* ---------------------------------------------------------------------
   The lanes that have a use
   --------------------------------------------------------------------- */

class demand
{
public:
  void compute (function *);
  unsigned int of_dest (rtx) const;

private:
  void use (rtx, unsigned int);
  void walk (rtx, unsigned int);
  void walk_all (const_rtx);

  auto_vec<unsigned short> m_lanes;
  bool m_changed;
};

/* Return the lanes of X, which an instruction sets, that have a use.  */

unsigned int
demand::of_dest (rtx x) const
{
  int first;
  rtx reg = vector_of (x, &first);
  if (!reg || REGNO (reg) >= m_lanes.length ())
    return 0xffff;
  int n = GET_MODE_SIZE (GET_MODE (x)) / 4;
  return (m_lanes[REGNO (reg)] >> first) & ((1 << n) - 1);
}

/* LANES of X are used.  */

void
demand::use (rtx x, unsigned int lanes)
{
  int first;
  rtx reg = vector_of (x, &first);
  if (!reg)
    {
      if (SUBREG_P (x))
	reg = SUBREG_REG (x);
      if (!reg || !REG_P (reg) || HARD_REGISTER_P (reg)
	  || !lanes_of (GET_MODE (reg)))
	return;
      lanes = 0xffff;
      first = 0;
    }
  int n = GET_MODE_SIZE (GET_MODE (x)) / 4;
  if (n < 16)
    lanes &= (1 << n) - 1;
  lanes = (lanes << first) & ((1 << lanes_of (GET_MODE (reg))) - 1);
  unsigned int regno = REGNO (reg);
  if ((m_lanes[regno] | lanes) != m_lanes[regno])
    {
      m_lanes[regno] |= lanes;
      m_changed = true;
    }
}

/* All of X is used.  */

void
demand::walk_all (const_rtx x)
{
  subrtx_iterator::array_type array;
  FOR_EACH_SUBRTX (iter, array, x, NONCONST)
    if (REG_P (*iter))
      use (const_cast<rtx> (*iter), 0xffff);
}

/* LANES of the value of X are used.  */

void
demand::walk (rtx x, unsigned int lanes)
{
  if (CONSTANT_P (x))
    return;
  if (REG_P (x) || (SUBREG_P (x) && REG_P (SUBREG_REG (x))))
    {
      use (x, lanes);
      return;
    }
  if (!VECTOR_MODE_P (GET_MODE (x)) && GET_CODE (x) != UNSPEC)
    {
      walk_all (x);
      return;
    }

  switch (GET_CODE (x))
    {
    case NEG: case ABS: case FLOAT: case FIX: case SMIN: case SMAX:
    case PLUS: case MINUS: case MULT: case DIV:
      for (int i = 0; i < GET_RTX_LENGTH (GET_CODE (x)); i++)
	walk (XEXP (x, i), lanes);
      return;

    case VEC_DUPLICATE:
      walk (XEXP (x, 0), 1);
      return;

    case VEC_CONCAT:
      {
	int n = GET_MODE_SIZE (GET_MODE (XEXP (x, 0))) / 4;
	walk (XEXP (x, 0), lanes & ((1 << n) - 1));
	walk (XEXP (x, 1), lanes >> n);
	return;
      }

    case VEC_SELECT:
      {
	unsigned int from = 0;
	for (int i = 0; i < XVECLEN (XEXP (x, 1), 0); i++)
	  if (lanes & (1 << i))
	    from |= 1 << INTVAL (XVECEXP (XEXP (x, 1), 0, i));
	walk (XEXP (x, 0), from);
	return;
      }

    case UNSPEC:
      {
	unsigned int each = 0xffff;
	switch (XINT (x, 1))
	  {
	  case UNSPEC_VFPU_RCP: case UNSPEC_VFPU_NRCP: case UNSPEC_VFPU_RSQ:
	  case UNSPEC_VFPU_SQRT: case UNSPEC_VFPU_SIN: case UNSPEC_VFPU_NSIN:
	  case UNSPEC_VFPU_COS: case UNSPEC_VFPU_ASIN: case UNSPEC_VFPU_EXP2:
	  case UNSPEC_VFPU_REXP2: case UNSPEC_VFPU_LOG2:
	  case UNSPEC_VFPU_SAT0: case UNSPEC_VFPU_SAT1: case UNSPEC_VFPU_SGN:
	  case UNSPEC_VFPU_OCP:
	    each = lanes;
	    break;

	  case UNSPEC_VFPU_DOT3: case UNSPEC_VFPU_CRSP:
	    each = 7;
	    break;

	  case UNSPEC_VFPU_HDP:
	    walk (XVECEXP (x, 0, 0), 7);
	    walk (XVECEXP (x, 0, 1), 15);
	    return;

	  case UNSPEC_VFPU_MMUL3:
	    each = 0x777;
	    break;

	  case UNSPEC_VFPU_TFM3:
	    walk (XVECEXP (x, 0, 0), 0x777);
	    walk (XVECEXP (x, 0, 1), 7);
	    return;

	  case UNSPEC_VFPU_LANES: case UNSPEC_VFPU_APART:
	    {
	      int op = INTVAL (XVECEXP (x, 0, XVECLEN (x, 0) - 2));
	      if (mips_vfpu_op_size (op) == 't' && op != VFPU_OP_vhdp_t)
		each = 7;
	      break;
	    }

	  default:
	    break;
	  }
	for (int i = 0; i < XVECLEN (x, 0); i++)
	  walk (XVECEXP (x, 0, i), each);
	return;
      }

    default:
      walk_all (x);
      return;
    }
}

void
demand::compute (function *fn)
{
  m_lanes.safe_grow_cleared (max_reg_num ());
  do
    {
      m_changed = false;
      basic_block bb;
      FOR_EACH_BB_REVERSE_FN (bb, fn)
	{
	  rtx_insn *insn;
	  FOR_BB_INSNS_REVERSE (bb, insn)
	    {
	      if (!NONDEBUG_INSN_P (insn))
		continue;
	      rtx pat = PATTERN (insn);
	      if (GET_CODE (pat) == CLOBBER)
		continue;
	      if (GET_CODE (pat) != SET)
		{
		  walk_all (pat);
		  continue;
		}
	      rtx dest = SET_DEST (pat);
	      if (REG_P (dest) || (SUBREG_P (dest) && REG_P (SUBREG_REG (dest))))
		{
		  int first;
		  rtx reg = SUBREG_P (dest) ? SUBREG_REG (dest) : dest;
		  /* A set of something else than whole lanes.  */
		  if (lanes_of (GET_MODE (reg)) && !HARD_REGISTER_P (reg)
		      && !vector_of (dest, &first))
		    use (reg, 0xffff);
		}
	      else
		walk_all (dest);
	      walk (SET_SRC (pat), of_dest (dest));
	    }
	}
    }
  while (m_changed);
}

/* ---------------------------------------------------------------------
   Vectors made of numbers
   --------------------------------------------------------------------- */

/* Where a number comes from: a lane of a quad, a constant or, if both are
   null, something else.  NEG_P and ABS_P are what happens to it.  */
struct origin
{
  /* The number itself, for a move into a lane.  */
  rtx value;
  /* The quad: a register, or a column of a matrix.  */
  rtx base;
  int column;
  int lane;
  rtx constant;
  bool neg_p;
  bool abs_p;

  bool lane_p () const { return base && !constant; }
  bool signs_p () const { return neg_p || abs_p; }
};

/* How to make a vector.  */
struct plan
{
  rtx_insn *insn;
  unsigned int lanes;
  origin from[4];
  /* The lanes that the first instruction sets: a copy of BASE, a vector of
     constants, or nothing.  */
  enum { NOTHING, COPY, CONSTANTS } first;
  rtx base;
  int column;
  unsigned int done;
};

class places;

class lanes_pass
{
public:
  lanes_pass (function *fn) : m_fn (fn) {}
  void run ();

private:
  bool same_value_p (rtx, rtx_insn *, rtx_insn *);
  bool trace_step (rtx *, rtx_insn **, origin *, rtx_insn *);
  void trace (rtx, rtx_insn *, origin *);
  bool find_plan (rtx_insn *, plan *);
  void apply (plan &);
  void remove_useless (rtx_insn *);
  void change_sign (rtx_insn *, const places &);
  bool change_compare (rtx_insn *);

  function *m_fn;
  demand m_demand;
};

/* Return true if INSN is one that find_plan looks at.  */

static bool
assembly_p (rtx_insn *insn)
{
  if (!NONDEBUG_INSN_P (insn) || GET_CODE (PATTERN (insn)) != SET)
    return false;
  rtx src = SET_SRC (PATTERN (insn));
  return (GET_MODE (src) == V4SFmode
	  && (GET_CODE (src) == VEC_CONCAT
	      || (GET_CODE (src) == VEC_SELECT
		  && GET_CODE (XEXP (src, 0)) == VEC_CONCAT)));
}

/* Return true if DEF always runs before INSN.  */

static bool
always_before_p (rtx_insn *def, rtx_insn *insn)
{
  if (BLOCK_FOR_INSN (def) == BLOCK_FOR_INSN (insn))
    return DF_INSN_LUID (def) < DF_INSN_LUID (insn);
  return dominated_by_p (CDI_DOMINATORS, BLOCK_FOR_INSN (insn),
			 BLOCK_FOR_INSN (def));
}

/* DEF sets a register that TO reads, and reads pseudo REG.  Return true if REG
   has the same value in TO.  */

bool
lanes_pass::same_value_p (rtx reg, rtx_insn *def, rtx_insn *to)
{
  if (HARD_REGISTER_P (reg))
    return false;
  /* A single instruction may set REG after DEF, for the next iteration of a
     loop.  */
  df_ref only = DF_REG_DEF_CHAIN (REGNO (reg));
  if (DF_REG_DEF_COUNT (REGNO (reg)) == 1
      && !DF_REF_IS_ARTIFICIAL (only)
      && always_before_p (DF_REF_INSN (only), def))
    return true;
  return (BLOCK_FOR_INSN (def) == BLOCK_FOR_INSN (to)
	  && !reg_set_between_p (reg, def, to));
}

/* *X is a number that *USER reads.  Replace it with the number that it is a
   copy of, and *USER with the instruction that makes the copy, if ROOT can read
   that number too.  Update the signs in *O.  */

bool
lanes_pass::trace_step (rtx *x, rtx_insn **user, origin *o, rtx_insn *root)
{
  int lane = 0;
  rtx reg = *x;
  if (SUBREG_P (reg))
    {
      reg = vector_of (reg, &lane);
      if (!reg || GET_MODE (reg) != V4SFmode)
	return false;
    }
  if (!REG_P (reg) || HARD_REGISTER_P (reg))
    return false;

  rtx_insn *def = single_def (reg);
  if (!def || !always_before_p (def, *user))
    return false;
  rtx src = SET_SRC (PATTERN (def));
  bool neg_p = false, abs_p = false;
  if (GET_MODE (src) != GET_MODE (reg))
    return false;

  if (GET_CODE (src) == NEG || GET_CODE (src) == ABS)
    {
      neg_p = GET_CODE (src) == NEG;
      abs_p = !neg_p;
      src = XEXP (src, 0);
    }
  else if (GET_MODE (reg) == V4SFmode)
    {
      if (GET_CODE (src) == VEC_SELECT)
	{
	  lane = INTVAL (XVECEXP (XEXP (src, 1), 0, lane));
	  src = XEXP (src, 0);
	}
      if (GET_CODE (src) == VEC_DUPLICATE)
	src = XEXP (src, 0);
      else
	while (GET_CODE (src) == VEC_CONCAT)
	  {
	    int n = GET_MODE_NUNITS (GET_MODE (src)) / 2;
	    src = XEXP (src, lane >= n);
	    lane &= n - 1;
	  }
    }

  if (MEM_P (src))
    src = avoid_constant_pool_reference (src);
  if (GET_CODE (src) == CONST_VECTOR)
    src = CONST_VECTOR_ELT (src, lane);
  else if (GET_MODE (src) == V4SFmode)
    src = REG_P (src) || SUBREG_P (src)
	  ? simplify_gen_subreg (SFmode, src, V4SFmode, 4 * lane) : NULL_RTX;
  if (!src || GET_MODE (src) != SFmode)
    return false;

  if (GET_CODE (src) != CONST_DOUBLE)
    {
      rtx inner = SUBREG_P (src) ? SUBREG_REG (src) : src;
      if (!REG_P (inner) || !same_value_p (inner, def, root))
	return false;
    }

  if (!o->abs_p)
    {
      o->neg_p ^= neg_p;
      o->abs_p = abs_p;
    }
  *x = src;
  *user = def;
  return true;
}

/* Set *O to the origin of X, a number that ROOT reads.  */

void
lanes_pass::trace (rtx x, rtx_insn *root, origin *o)
{
  rtx_insn *user = root;
  memset (o, 0, sizeof *o);
  o->value = x;

  origin now = *o;
  for (int depth = 0; depth < 10; depth++)
    {
      int lane;
      if (GET_CODE (x) == CONST_DOUBLE)
	{
	  if (now.abs_p)
	    x = simplify_unary_operation (ABS, SFmode, x, SFmode);
	  if (now.neg_p && x)
	    x = simplify_unary_operation (NEG, SFmode, x, SFmode);
	  if (x && GET_CODE (x) == CONST_DOUBLE)
	    {
	      now.constant = x;
	      now.neg_p = now.abs_p = false;
	      *o = now;
	    }
	  return;
	}
      if (rtx vector = SUBREG_P (x) ? vector_of (x, &lane) : NULL_RTX)
	{
	  now.base = vector;
	  now.column = lane >> 2;
	  now.lane = lane & 3;
	  *o = now;
	  if (!o->signs_p ())
	    o->value = x;
	}
      if (!trace_step (&x, &user, &now, root))
	return;
    }
}

/* Return true if a prefix can make constant X.  */

static bool
prefix_constant_p (rtx x)
{
  return mips_vfpu_prefix_number (x) >= 0;
}

/* Return the number of instructions that put O into a lane.  */

static int
lane_cost (const origin &o)
{
  if (o.constant)
    return mips_vfpu_half_constant_p (o.constant) ? 1 : 2;
  return o.lane_p () && o.signs_p () ? 2 : 1;
}

/* INSN makes a vector of numbers.  Find the best way.  */

bool
lanes_pass::find_plan (rtx_insn *insn, plan *p)
{
  rtx src = SET_SRC (PATTERN (insn));
  p->insn = insn;
  p->lanes = m_demand.of_dest (SET_DEST (PATTERN (insn))) & 15;

  int separate = 0, zeros = 0, constants = 0;
  for (int i = 0; i < 4; i++)
    {
      rtx x = src;
      int lane = i;
      if (GET_CODE (x) == VEC_SELECT)
	{
	  lane = INTVAL (XVECEXP (XEXP (x, 1), 0, i));
	  x = XEXP (x, 0);
	}
      while (GET_CODE (x) == VEC_CONCAT)
	{
	  int n = GET_MODE_NUNITS (GET_MODE (x)) / 2;
	  x = XEXP (x, lane >= n);
	  lane &= n - 1;
	}
      if (GET_MODE (x) == V4SFmode)
	x = simplify_gen_subreg (SFmode, x, V4SFmode, 4 * lane);
      if (!x)
	return false;
      trace (x, insn, &p->from[i]);
      if (!(p->lanes & (1 << i)))
	continue;
      separate += lane_cost (p->from[i]);
      if (rtx c = p->from[i].constant)
	{
	  zeros += c == CONST0_RTX (SFmode);
	  constants += prefix_constant_p (c);
	}
    }

  int best = separate;
  p->first = plan::NOTHING;
  p->done = 0;

  /* A copy of a quad, with a prefix or not.  */
  for (int i = 0; i < 4; i++)
    if ((p->lanes & (1 << i)) && p->from[i].lane_p ())
      {
	unsigned int done = 0;
	bool identity_p = true;
	int cost = 0, found = 0;
	for (int j = 0; j < 4; j++)
	  {
	    const origin &o = p->from[j];
	    if (!(p->lanes & (1 << j)))
	      continue;
	    if (o.lane_p () && o.base == p->from[i].base
		&& o.column == p->from[i].column)
	      {
		found++;
		done |= 1 << j;
	      }
	    else if (!o.constant || !prefix_constant_p (o.constant))
	      cost += lane_cost (o);
	  }
	/* Constants need a prefix, so don't add one just for a zero.  */
	int others = 0;
	for (int j = 0; j < 4; j++)
	  if (done & (1 << j))
	    identity_p &= p->from[j].lane == j && !p->from[j].signs_p ();
	  else if ((p->lanes & (1 << j)) && p->from[j].constant
		   && prefix_constant_p (p->from[j].constant))
	    others++;
	if (identity_p && others <= 1)
	  cost += 1 + others;
	else
	  {
	    cost += 2;
	    for (int j = 0; j < 4; j++)
	      if ((p->lanes & (1 << j)) && p->from[j].constant
		  && prefix_constant_p (p->from[j].constant))
		done |= 1 << j;
	  }
	if (cost < best || (cost == best && found >= 3))
	  {
	    best = cost;
	    p->first = plan::COPY;
	    p->base = p->from[i].base;
	    p->column = p->from[i].column;
	    p->done = done;
	  }
      }

  /* A vector of constants.  */
  if (p->first == plan::NOTHING && MAX (zeros, constants) >= 2)
    {
      int by_zero = zeros >= 2 ? separate - zeros + 1 : INT_MAX;
      int by_prefix = 2;
      for (int i = 0; i < 4; i++)
	if ((p->lanes & (1 << i))
	    && !(p->from[i].constant
		 && prefix_constant_p (p->from[i].constant)))
	  by_prefix += lane_cost (p->from[i]);
      if (MIN (by_zero, by_prefix) < best)
	{
	  p->first = plan::CONSTANTS;
	  for (int i = 0; i < 4; i++)
	    if ((p->lanes & (1 << i))
		&& p->from[i].constant
		&& (by_zero <= by_prefix
		    ? p->from[i].constant == CONST0_RTX (SFmode)
		    : prefix_constant_p (p->from[i].constant)))
	      p->done |= 1 << i;
	}
    }
  return true;
}

/* Replace the instruction of P.  */

void
lanes_pass::apply (plan &p)
{
  rtx dest = SET_DEST (PATTERN (p.insn));
  bool new_p = !REG_P (dest);
  for (int i = 0; i < 4 && !new_p; i++)
    new_p = (reg_overlap_mentioned_p (dest, p.from[i].value)
	     || (p.from[i].base
		 && reg_overlap_mentioned_p (dest, p.from[i].base)));
  rtx x = new_p ? gen_reg_rtx (V4SFmode) : dest;

  start_sequence ();
  switch (p.first)
    {
    case plan::NOTHING:
      emit_clobber (x);
      break;

    case plan::COPY:
      {
	rtx base = simplify_gen_subreg (V4SFmode, p.base, GET_MODE (p.base),
					16 * p.column);
	bool identity_p = true, prefix_p = false;
	int code = 1 << 24;
	rtvec lanes = rtvec_alloc (4);
	for (int i = 0; i < 4; i++)
	  {
	    const origin &o = p.from[i];
	    int lane = i, one = i;
	    if (p.done & (1 << i))
	      {
		if (o.constant)
		  {
		    int number = mips_vfpu_prefix_number (o.constant);
		    one = 32 | number;
		    prefix_p = true;
		  }
		else
		  {
		    lane = o.lane;
		    one = lane | (o.neg_p ? 8 : 0) | (o.abs_p ? 16 : 0);
		    prefix_p |= o.signs_p ();
		  }
	      }
	    identity_p &= lane == i;
	    code |= one << (6 * i);
	    RTVEC_ELT (lanes, i) = GEN_INT (lane);
	  }
	if (prefix_p)
	  emit_insn (gen_vfpu_swizzle (x, base, GEN_INT (code)));
	else if (identity_p)
	  emit_move_insn (x, base);
	else
	  emit_insn (gen_rtx_SET (x, gen_rtx_VEC_SELECT
				  (V4SFmode, base,
				   gen_rtx_PARALLEL (VOIDmode, lanes))));
	break;
      }

    case plan::CONSTANTS:
      {
	rtvec v = rtvec_alloc (4);
	for (int i = 0; i < 4; i++)
	  RTVEC_ELT (v, i) = (p.done & (1 << i) ? p.from[i].constant
			      : CONST0_RTX (SFmode));
	emit_move_insn (x, gen_rtx_CONST_VECTOR (V4SFmode, v));
	break;
      }
    }
  for (int i = 0; i < 4; i++)
    if (p.lanes & ~p.done & (1 << i))
      emit_move_insn (simplify_gen_subreg (SFmode, x, V4SFmode, 4 * i),
		      p.from[i].constant ? p.from[i].constant
		      : copy_rtx (p.from[i].value));
  if (x != dest)
    emit_move_insn (copy_rtx (dest), x);
  rtx_insn *seq = end_sequence ();

  if (dump_file)
    fprintf (dump_file, "Insn %d: lanes %#x, first %d for %#x.\n",
	     INSN_UID (p.insn), p.lanes, (int) p.first, p.done);
  emit_insn_before_setloc (seq, p.insn, INSN_LOCATION (p.insn));
  delete_insn (p.insn);
}

/* Remove INSN if it only sets lanes that have no use.  If some have none,
   other passes mustn't think that they know their value.  */

void
lanes_pass::remove_useless (rtx_insn *insn)
{
  if (!NONDEBUG_INSN_P (insn) || GET_CODE (PATTERN (insn)) != SET)
    return;
  rtx dest = SET_DEST (PATTERN (insn)), src = SET_SRC (PATTERN (insn));
  int first;
  if (SUBREG_P (dest)
      && vector_of (dest, &first)
      && m_demand.of_dest (dest) == 0
      && !side_effects_p (src)
      && !may_trap_p (src))
    {
      delete_insn (insn);
      return;
    }
  if (rtx reg = vector_of (dest, &first))
    if (m_demand.of_dest (reg) != (1u << lanes_of (GET_MODE (reg))) - 1)
      if (rtx note = find_reg_equal_equiv_note (insn))
	remove_note (insn, note);
}

/* ---------------------------------------------------------------------
   Numbers alone
   --------------------------------------------------------------------- */

/* Return true if the VFPU has X, a number.  */

static bool
vfpu_value_p (rtx x, int depth = 0)
{
  if (SUBREG_P (x))
    return VFPU_MODE_P (GET_MODE (SUBREG_REG (x)));
  rtx_insn *def = REG_P (x) ? single_def (x) : NULL;
  if (!def || depth > 5)
    return false;
  rtx src = SET_SRC (PATTERN (def));
  switch (GET_CODE (src))
    {
    case UNSPEC:
      return true;
    case NEG: case ABS:
      return vfpu_value_p (XEXP (src, 0), depth + 1);
    case SUBREG:
      return vfpu_value_p (src, depth + 1);
    default:
      return false;
    }
}

/* Return true if pseudo REG, a number, has uses, all in the VFPU.  */

static bool
vfpu_uses_p (rtx reg)
{
  bool found = false;
  if (!REG_P (reg) || HARD_REGISTER_P (reg))
    return false;
  for (df_ref use = DF_REG_USE_CHAIN (REGNO (reg)); use;
       use = DF_REF_NEXT_REG (use))
    {
      if (DF_REF_IS_ARTIFICIAL (use))
	return false;
      rtx_insn *insn = DF_REF_INSN (use);
      if (DEBUG_INSN_P (insn))
	continue;
      rtx set = single_set (insn);
      if (!set)
	return false;
      rtx dest = SET_DEST (set);
      if (!(SUBREG_P (dest) && VFPU_MODE_P (GET_MODE (SUBREG_REG (dest))))
	  && !(REG_P (dest) && VFPU_MODE_P (GET_MODE (dest)))
	  && GET_CODE (SET_SRC (set)) != UNSPEC)
	return false;
      found = true;
    }
  return found;
}

/* If X is always the same constant, return it.  */

static rtx
constant_of (rtx x)
{
  rtx_insn *def = REG_P (x) ? single_def (x) : NULL;
  if (def)
    x = avoid_constant_pool_reference (SET_SRC (PATTERN (def)));
  return GET_CODE (x) == CONST_DOUBLE ? x : NULL_RTX;
}

/* Return true if the value of expression X, a number or a vector of numbers, is
   never a denormal.  VISITED are the registers that depend on it.  */

static bool
not_denormal_p (rtx x, auto_vec<unsigned int, 16> &visited)
{
  if (GET_CODE (x) == CONST_DOUBLE)
    {
      long value;
      REAL_VALUE_TO_TARGET_SINGLE (*CONST_DOUBLE_REAL_VALUE (x), value);
      return (value & 0x7f800000) != 0 || (value & 0x7fffffff) == 0;
    }
  if (SUBREG_P (x))
    {
      if (GET_MODE (x) != SFmode || GET_MODE (SUBREG_REG (x)) != V4SFmode)
	return false;
      x = SUBREG_REG (x);
    }
  if (REG_P (x))
    {
      unsigned int regno = REGNO (x);
      if (HARD_REGISTER_P (x) || DF_REG_DEF_COUNT (regno) == 0)
	return false;
      if (visited.contains (regno))
	return true;
      if (visited.length () >= 16)
	return false;
      visited.quick_push (regno);
      for (df_ref def = DF_REG_DEF_CHAIN (regno); def;
	   def = DF_REF_NEXT_REG (def))
	{
	  if (DF_REF_IS_ARTIFICIAL (def))
	    return false;
	  rtx pat = PATTERN (DF_REF_INSN (def));
	  if (GET_CODE (pat) != SET || !rtx_equal_p (SET_DEST (pat), x))
	    return false;
	  rtx src = SET_SRC (pat);
	  if (MEM_P (src))
	    src = avoid_constant_pool_reference (src);
	  if (!not_denormal_p (src, visited))
	    return false;
	}
      return true;
    }

  switch (GET_CODE (x))
    {
    case NEG: case ABS:
      return not_denormal_p (XEXP (x, 0), visited);

    case PLUS: case MINUS: case MULT:
      /* The FPU does compute denormals.  */
      return GET_MODE (x) == V4SFmode;

    case UNSPEC:
      switch (XINT (x, 1))
	{
	case UNSPEC_VFPU_DOT: case UNSPEC_VFPU_DOT3: case UNSPEC_VFPU_HDP:
	case UNSPEC_VFPU_FAD: case UNSPEC_VFPU_AVG: case UNSPEC_VFPU_CRSP:
	case UNSPEC_VFPU_QMUL: case UNSPEC_VFPU_TFM4: case UNSPEC_VFPU_HTFM4:
	case UNSPEC_VFPU_TFM3: case UNSPEC_VFPU_HTFM3: case UNSPEC_VFPU_RCP:
	case UNSPEC_VFPU_NRCP: case UNSPEC_VFPU_RSQ: case UNSPEC_VFPU_SQRT:
	case UNSPEC_VFPU_ADD: case UNSPEC_VFPU_SUB: case UNSPEC_VFPU_MUL:
	  return true;
	case UNSPEC_VFPU_NEG: case UNSPEC_VFPU_ABS:
	  return not_denormal_p (XVECEXP (x, 0, 0), visited);
	default:
	  return false;
	}

    default:
      return false;
    }
}

/* Where to compute the sums, the differences and the products of numbers.  The
   FPU and the VFPU are as fast, but a number needs many cycles to go from one
   to the other: more to leave the VFPU, which holds the processor.  */

enum
{
  COST_TO_VFPU = 5, COST_TO_FPU = 9, COST_STORE = 4, COST_SIGN = 4,
  /* The VFPU gives its result a little later.  */
  COST_ARITHMETIC = 2
};

class places
{
public:
  places (function *fn) : m_fn (fn) {}
  void run ();
  bool computed_there_p (rtx) const;

private:
  /* What a register that holds a number is.  FREE has only constants and
     numbers from memory: any place can load it.  */
  enum kind { UNKNOWN, IN_FPU, IN_VFPU, FREE, MOVABLE };

  static bool arithmetic_p (const_rtx);
  static bool vfpu_source_p (const_rtx);
  kind classify (rtx);
  kind kind_of (rtx);
  bool vfpu_p (rtx);
  int freq (rtx_insn *);
  int freq_out (rtx_insn *);
  int cost (rtx);
  int total (vec<rtx> &);
  void collect (rtx, vec<rtx> &);
  void improve (vec<rtx> &);
  rtx operand (rtx, rtx_insn *);

  function *m_fn;
  auto_vec<unsigned char> m_kind;
  auto_vec<bool> m_vfpu;
  auto_vec<bool> m_seen;
  /* What sets the registers of the group.  */
  auto_vec<rtx_insn *> m_defs;
};

bool
places::arithmetic_p (const_rtx x)
{
  return ((GET_CODE (x) == PLUS || GET_CODE (x) == MINUS
	   || GET_CODE (x) == MULT)
	  && GET_MODE (x) == SFmode
	  && REG_P (XEXP (x, 0)) && !HARD_REGISTER_P (XEXP (x, 0))
	  && REG_P (XEXP (x, 1)) && !HARD_REGISTER_P (XEXP (x, 1)));
}

/* Return true if the VFPU makes X.  */

bool
places::vfpu_source_p (const_rtx x)
{
  return (GET_CODE (x) == UNSPEC
	  || (SUBREG_P (x) && VFPU_MODE_P (GET_MODE (SUBREG_REG (x)))));
}

/* Return true if X is a copy, or a change of sign, of a pseudo.  */

static bool
copy_p (const_rtx x)
{
  if (GET_CODE (x) == NEG || GET_CODE (x) == ABS)
    x = XEXP (x, 0);
  return REG_P (x) && !HARD_REGISTER_P (x) && GET_MODE (x) == SFmode;
}

places::kind
places::classify (rtx reg)
{
  bool movable = false, vfpu = false, fpu = false;
  df_ref def = DF_REG_DEF_CHAIN (REGNO (reg));
  if (!def)
    return IN_FPU;
  for (; def; def = DF_REF_NEXT_REG (def))
    {
      if (DF_REF_IS_ARTIFICIAL (def))
	return IN_FPU;
      rtx pat = PATTERN (DF_REF_INSN (def));
      if (GET_CODE (pat) != SET || !rtx_equal_p (SET_DEST (pat), reg))
	return IN_FPU;
      rtx src = SET_SRC (pat);
      if (arithmetic_p (src) || copy_p (src))
	movable = true;
      else if (vfpu_source_p (src))
	vfpu = true;
      else if (REG_P (src) && FP_REG_P (REGNO (src)))
	/* An argument, or the result of a call.  */
	fpu = true;
      else if (!MEM_P (src) && !CONSTANT_P (src))
	return IN_FPU;
    }
  if (fpu && !movable)
    return IN_FPU;
  return movable ? MOVABLE : vfpu ? IN_VFPU : FREE;
}

places::kind
places::kind_of (rtx reg)
{
  unsigned int regno = REGNO (reg);
  if (m_kind[regno] == UNKNOWN)
    m_kind[regno] = classify (reg);
  return (kind) m_kind[regno];
}

/* Return true if REG is in the VFPU, as things stand.  */

bool
places::vfpu_p (rtx reg)
{
  kind k = kind_of (reg);
  return k == IN_VFPU || (k == MOVABLE && m_vfpu[REGNO (reg)]);
}

int
places::freq (rtx_insn *insn)
{
  return MAX (1, BLOCK_FOR_INSN (insn)->count.to_frequency (m_fn));
}

/* The same if a number leaves the VFPU for INSN.  It could have done it as soon
   as it was there: to wait for a path that is said to be rare gains nothing on
   the others, but to wait for the end of a loop does.  */

int
places::freq_out (rtx_insn *insn)
{
  int max = freq (insn);
  for (rtx_insn *def : m_defs)
    if (BLOCK_FOR_INSN (def)->loop_father
	== BLOCK_FOR_INSN (insn)->loop_father)
      max = MAX (max, freq (def));
  return max;
}

/* Return what it costs to have REG, and its uses, where they are.  */

int
places::cost (rtx reg)
{
  kind k = kind_of (reg);
  if (k == FREE)
    return 0;
  bool here = vfpu_p (reg);
  int sum = 0, cross = 0;

  if (k == MOVABLE)
    for (df_ref def = DF_REG_DEF_CHAIN (REGNO (reg)); def;
	 def = DF_REF_NEXT_REG (def))
      {
	rtx_insn *insn = DF_REF_INSN (def);
	rtx src = SET_SRC (PATTERN (insn));
	if (vfpu_source_p (src) && !here)
	  sum += COST_TO_FPU * freq (insn);
	if (REG_P (src) && HARD_REGISTER_P (src) && here)
	  sum += COST_TO_VFPU * freq (insn);
	if ((GET_CODE (src) == NEG || GET_CODE (src) == ABS)
	    && !here
	    && !MIPS_SIGN_INSNS_P (SFmode))
	  sum += COST_SIGN * freq (insn);
	if (arithmetic_p (src) && here)
	  sum += COST_ARITHMETIC * freq (insn);
      }

  for (df_ref use = DF_REG_USE_CHAIN (REGNO (reg)); use;
       use = DF_REF_NEXT_REG (use))
    {
      if (DF_REF_IS_ARTIFICIAL (use))
	{
	  cross = MAX (cross, here ? COST_TO_FPU : 0);
	  continue;
	}
      rtx_insn *insn = DF_REF_INSN (use);
      if (DEBUG_INSN_P (insn))
	continue;
      rtx set = single_set (insn);
      bool there = false;
      if (set)
	{
	  rtx dest = SET_DEST (set), src = SET_SRC (set);
	  if (MEM_P (dest) && src == reg)
	    {
	      if (here)
		sum += COST_STORE * freq (insn);
	      continue;
	    }
	  if (COMPARISON_P (src) && GET_MODE (XEXP (src, 0)) == SFmode)
	    {
	      /* The VFPU may be able to compare.  */
	      rtx other = XEXP (src, XEXP (src, 0) == reg);
	      if (REG_P (other) && !HARD_REGISTER_P (other)
		  && (kind_of (other) == FREE || vfpu_p (other)))
		there = here;
	    }
	  else if (REG_P (dest) && !HARD_REGISTER_P (dest)
		   && GET_MODE (dest) == SFmode
		   && (arithmetic_p (src) || copy_p (src)))
	    there = vfpu_p (dest);
	  else
	    there = (vfpu_source_p (src)
		     || VFPU_MODE_P (GET_MODE (dest))
		     || (SUBREG_P (dest)
			 && VFPU_MODE_P (GET_MODE (SUBREG_REG (dest)))));
	}
      if (there != here)
	cross = MAX (cross, (here ? COST_TO_FPU * freq_out (insn)
			     : COST_TO_VFPU * freq (insn)));
    }
  return sum + cross;
}

/* Add to REGS the movable registers that depend on REG, or that REG depends
   on.  The others that they use come after them, with a null between.  */

void
places::collect (rtx reg, vec<rtx> &regs)
{
  auto_vec<rtx, 16> fixed;
  m_seen[REGNO (reg)] = true;
  regs.safe_push (reg);
  auto add = [&] (rtx x)
    {
      if (!REG_P (x) || HARD_REGISTER_P (x) || GET_MODE (x) != SFmode)
	return;
      kind k = kind_of (x);
      if (k == MOVABLE)
	{
	  if (!m_seen[REGNO (x)])
	    {
	      m_seen[REGNO (x)] = true;
	      regs.safe_push (x);
	    }
	}
      else if (k != FREE && !fixed.contains (x))
	fixed.safe_push (x);
    };
  for (unsigned int i = 0; i < regs.length (); i++)
    {
      unsigned int regno = REGNO (regs[i]);
      for (df_ref def = DF_REG_DEF_CHAIN (regno); def;
	   def = DF_REF_NEXT_REG (def))
	{
	  rtx src = SET_SRC (PATTERN (DF_REF_INSN (def)));
	  if (arithmetic_p (src) || copy_p (src))
	    for (int j = 0; j < GET_RTX_LENGTH (GET_CODE (src)); j++)
	      {
		add (REG_P (src) ? src : XEXP (src, j));
		if (REG_P (src))
		  break;
	      }
	}
      for (df_ref use = DF_REG_USE_CHAIN (regno); use;
	   use = DF_REF_NEXT_REG (use))
	{
	  if (DF_REF_IS_ARTIFICIAL (use) || DEBUG_INSN_P (DF_REF_INSN (use)))
	    continue;
	  rtx set = single_set (DF_REF_INSN (use));
	  if (set && (arithmetic_p (SET_SRC (set)) || copy_p (SET_SRC (set))))
	    add (SET_DEST (set));
	}
    }
  regs.safe_push (NULL_RTX);
  regs.safe_splice (fixed);
}

int
places::total (vec<rtx> &regs)
{
  int sum = 0;
  for (rtx reg : regs)
    if (reg)
      sum += cost (reg);
  return sum;
}

/* Move registers of REGS one by one, as long as that helps.  */

void
places::improve (vec<rtx> &regs)
{
  int best = total (regs);
  bool changed = true;
  for (int turn = 0; changed && turn < 8; turn++)
    {
      changed = false;
      for (rtx reg : regs)
	{
	  if (!reg)
	    break;
	  bool &place = m_vfpu[REGNO (reg)];
	  place = !place;
	  int now = total (regs);
	  /* The FPU has the last word.  */
	  if (now < best || (now == best && !place))
	    {
	      best = now;
	      changed = true;
	    }
	  else
	    place = !place;
	}
    }
}

/* Return true if run has found that the VFPU should compute pseudo REG.  */

bool
places::computed_there_p (rtx reg) const
{
  return (REG_P (reg) && !HARD_REGISTER_P (reg)
	  && REGNO (reg) < m_vfpu.length () && m_vfpu[REGNO (reg)]);
}

/* X is an operand that INSN reads.  Return what the VFPU should read.  */

rtx
places::operand (rtx x, rtx_insn *insn)
{
  rtx value = constant_of (x);
  if (!value
      || (value != CONST0_RTX (SFmode) && !mips_vfpu_half_constant_p (value)))
    return x;
  rtx reg = gen_reg_rtx (SFmode);
  emit_insn_before_setloc (gen_vfpu_constsf (reg, value), insn,
			   INSN_LOCATION (insn));
  return reg;
}

void
places::run ()
{
  int n = max_reg_num ();
  m_kind.safe_grow_cleared (n);
  m_vfpu.safe_grow_cleared (n);
  m_seen.safe_grow_cleared (n);

  auto_vec<rtx_insn *> insns;
  basic_block bb;
  rtx_insn *insn;
  FOR_EACH_BB_FN (bb, m_fn)
    FOR_BB_INSNS (bb, insn)
      if (NONDEBUG_INSN_P (insn) && GET_CODE (PATTERN (insn)) == SET
	  && (arithmetic_p (SET_SRC (PATTERN (insn)))
	      || (copy_p (SET_SRC (PATTERN (insn)))
		  && !REG_P (SET_SRC (PATTERN (insn)))))
	  && REG_P (SET_DEST (PATTERN (insn)))
	  && !HARD_REGISTER_P (SET_DEST (PATTERN (insn))))
	insns.safe_push (insn);

  for (rtx_insn *insn : insns)
    {
      rtx reg = SET_DEST (PATTERN (insn));
      if (kind_of (reg) != MOVABLE || m_seen[REGNO (reg)])
	continue;
      auto_vec<rtx> regs;
      collect (reg, regs);
      /* Each turn looks at every register: leave the largest groups alone.  */
      if (regs.length () > 150)
	continue;
      m_defs.truncate (0);
      for (rtx r : regs)
	if (r)
	  for (df_ref def = DF_REG_DEF_CHAIN (REGNO (r)); def;
	       def = DF_REF_NEXT_REG (def))
	    if (!DF_REF_IS_ARTIFICIAL (def))
	      m_defs.safe_push (DF_REF_INSN (def));
      improve (regs);
      int fpu = total (regs);
      auto_vec<bool> kept;
      for (rtx r : regs)
	{
	  if (!r)
	    break;
	  kept.safe_push (m_vfpu[REGNO (r)]);
	  m_vfpu[REGNO (r)] = true;
	}
      improve (regs);
      if (total (regs) >= fpu)
	for (unsigned int i = 0; i < kept.length (); i++)
	  m_vfpu[REGNO (regs[i])] = kept[i];
    }

  for (rtx_insn *insn : insns)
    {
      rtx dest = SET_DEST (PATTERN (insn)), src = SET_SRC (PATTERN (insn));
      if (!m_vfpu[REGNO (dest)] || !arithmetic_p (src))
	continue;
      if (dump_file)
	fprintf (dump_file, "Insn %d: the VFPU computes.\n", INSN_UID (insn));
      rtx a = operand (XEXP (src, 0), insn);
      rtx b = (rtx_equal_p (XEXP (src, 0), XEXP (src, 1))
	       ? a : operand (XEXP (src, 1), insn));
      rtx x = (GET_CODE (src) == PLUS ? gen_vfpu_addsf (dest, a, b)
	       : GET_CODE (src) == MINUS ? gen_vfpu_subsf (dest, a, b)
	       : gen_vfpu_mulsf (dest, a, b));
      emit_insn_before_setloc (x, insn, INSN_LOCATION (insn));
      delete_insn (insn);
    }
}

/* INSN changes the sign of a number.  Do it in the VFPU if this is the best
   place, otherwise in the FPU, or with integers if its instructions are not
   allowed.  */

void
lanes_pass::change_sign (rtx_insn *insn, const places &where)
{
  if (!NONDEBUG_INSN_P (insn)
      || GET_CODE (PATTERN (insn)) != SET)
    return;
  rtx src = SET_SRC (PATTERN (insn)), dest = SET_DEST (PATTERN (insn));
  if (GET_MODE (src) != SFmode
      || (GET_CODE (src) != NEG && GET_CODE (src) != ABS))
    return;
  if (vfpu_value_p (XEXP (src, 0)) || vfpu_uses_p (dest)
      || where.computed_there_p (dest))
    {
      /* This leaves no choice to the register allocator, which does not know
	 what it costs to go from one unit to the other.  */
      if (MIPS_SIGN_INSNS_P (SFmode))
	validate_change (insn, &SET_SRC (PATTERN (insn)),
			 gen_rtx_UNSPEC (SFmode, gen_rtvec (1, XEXP (src, 0)),
					 GET_CODE (src) == NEG
					 ? UNSPEC_VFPU_NEG : UNSPEC_VFPU_ABS),
			 false);
      return;
    }
  if (MIPS_SIGN_INSNS_P (SFmode))
    return;

  start_sequence ();
  rtx x = force_reg (SImode, gen_lowpart (SImode, XEXP (src, 0)));
  if (GET_CODE (src) == NEG)
    x = expand_simple_binop (SImode, XOR, x,
			     gen_int_mode (HOST_WIDE_INT_1U << 31, SImode),
			     NULL_RTX, 1, OPTAB_DIRECT);
  else
    x = expand_simple_binop (SImode, AND, x, GEN_INT (0x7fffffff), NULL_RTX, 1,
			     OPTAB_DIRECT);
  emit_move_insn (dest, gen_lowpart (SFmode, force_reg (SImode, x)));
  rtx_insn *seq = end_sequence ();
  emit_insn_before_setloc (seq, insn, INSN_LOCATION (insn));
  delete_insn (insn);
}

/* Return true if the FPU computes something with X.  */

static bool
fpu_use_p (rtx x)
{
  if (!REG_P (x))
    return false;
  for (df_ref use = DF_REG_USE_CHAIN (REGNO (x)); use;
       use = DF_REF_NEXT_REG (use))
    {
      if (DF_REF_IS_ARTIFICIAL (use))
	return true;
      rtx_insn *insn = DF_REF_INSN (use);
      rtx set = NONDEBUG_INSN_P (insn) ? single_set (insn) : NULL_RTX;
      if (set
	  && (ARITHMETIC_P (SET_SRC (set)) || UNARY_P (SET_SRC (set)))
	  && !COMPARISON_P (SET_SRC (set))
	  && !VECTOR_MODE_P (GET_MODE (SET_SRC (set)))
	  && GET_CODE (SET_SRC (set)) != NEG
	  && GET_CODE (SET_SRC (set)) != ABS)
	return true;
    }
  return false;
}

/* If INSN is a comparison of the FPU, which only the next instruction reads, a
   branch, make the VFPU do it if it has the numbers and the result is the
   same.  */

bool
lanes_pass::change_compare (rtx_insn *insn)
{
  if (!NONDEBUG_INSN_P (insn) || GET_CODE (PATTERN (insn)) != SET)
    return false;
  rtx cc = SET_DEST (PATTERN (insn)), test = SET_SRC (PATTERN (insn));
  if (!REG_P (cc) || REGNO (cc) != FPSW_REGNUM || !COMPARISON_P (test)
      || GET_MODE (XEXP (test, 0)) != SFmode)
    return false;

  rtx_insn *jump = next_nonnote_nondebug_insn (insn);
  if (!jump || jump != BB_END (BLOCK_FOR_INSN (insn)) || !any_condjump_p (jump)
      || bitmap_bit_p (df_get_live_out (BLOCK_FOR_INSN (insn)), FPSW_REGNUM))
    return false;
  rtx branch = XEXP (SET_SRC (pc_set (jump)), 0);
  if (!rtx_equal_p (XEXP (branch, 0), cc)
      || XEXP (branch, 1) != const0_rtx
      || (GET_CODE (branch) != EQ && GET_CODE (branch) != NE))
    return false;

  rtx a = XEXP (test, 0), b = XEXP (test, 1);
  rtx ca = constant_of (a), cb = constant_of (b);
  auto_vec<unsigned int, 16> seen_a, seen_b;
  if ((ca && cb)
      || !not_denormal_p (ca ? ca : a, seen_a)
      || !not_denormal_p (cb ? cb : b, seen_b)
      || (!ca && fpu_use_p (a))
      || (!cb && fpu_use_p (b)))
    return false;

  bool invert_p;
  start_sequence ();
  rtx vcc = mips_vfpu_emit_compare (GET_CODE (test), a, b,
				    ca == CONST0_RTX (SFmode),
				    cb == CONST0_RTX (SFmode), &invert_p);
  rtx_insn *seq = end_sequence ();
  if (!vcc)
    return false;

  invert_p ^= GET_CODE (branch) == EQ;
  rtx x = gen_rtx_fmt_ee (invert_p ? EQ : NE, VOIDmode, vcc, const0_rtx);
  if (!validate_change (jump, &XEXP (SET_SRC (pc_set (jump)), 0), x, false))
    return false;
  if (dump_file)
    fprintf (dump_file, "Insn %d: the VFPU compares.\n", INSN_UID (insn));
  emit_insn_before_setloc (seq, insn, INSN_LOCATION (insn));
  delete_insn (insn);
  return true;
}

void
lanes_pass::run ()
{
  basic_block bb;
  rtx_insn *insn, *next;

  df_analyze ();
  calculate_dominance_info (CDI_DOMINATORS);
  m_demand.compute (m_fn);

  auto_vec<plan> plans;
  FOR_EACH_BB_FN (bb, m_fn)
    FOR_BB_INSNS (bb, insn)
      if (assembly_p (insn))
	{
	  plan p;
	  bool ok = find_plan (insn, &p);
	  gcc_assert (ok);
	  plans.safe_push (p);
	}
  for (plan &p : plans)
    apply (p);
  FOR_EACH_BB_FN (bb, m_fn)
    FOR_BB_INSNS_SAFE (bb, insn, next)
      remove_useless (insn);

  if (!plans.is_empty ())
    run_fast_dce ();
  df_analyze ();

  if (!TARGET_VFPU_SCALAR || MIPS_SIGN_INSNS_P (SFmode))
    {
      places where (m_fn);
      if (!TARGET_VFPU_SCALAR)
	where.run ();
      df_analyze ();
      FOR_EACH_BB_FN (bb, m_fn)
	FOR_BB_INSNS_SAFE (bb, insn, next)
	  change_sign (insn, where);
    }
  if (!TARGET_VFPU_SCALAR)
    {
      df_analyze ();
      FOR_EACH_BB_FN (bb, m_fn)
	FOR_BB_INSNS_SAFE (bb, insn, next)
	  if (change_compare (insn))
	    break;
    }
}

const pass_data pass_data_mips_vfpu_lanes =
{
  RTL_PASS, /* type */
  "vfpu_lanes", /* name */
  OPTGROUP_NONE, /* optinfo_flags */
  TV_MACH_DEP, /* tv_id */
  0, /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  TODO_df_finish, /* todo_flags_finish */
};

class pass_mips_vfpu_lanes : public rtl_opt_pass
{
public:
  pass_mips_vfpu_lanes (gcc::context *ctxt)
    : rtl_opt_pass (pass_data_mips_vfpu_lanes, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 0 && TARGET_VFPU;
  }
  unsigned int execute (function *fn) final override
  {
    lanes_pass (fn).run ();
    return 0;
  }
};

/* ---------------------------------------------------------------------
   Columns of matrices
   --------------------------------------------------------------------- */

/* Return true if INSN mentions MATRIX in its result and in its operands,
   although they can't share registers.  */

static bool
conflict_p (rtx_insn *insn, rtx matrix)
{
  rtx pat = PATTERN (insn);
  if (GET_CODE (pat) != SET
      || !reg_mentioned_p (matrix, SET_DEST (pat))
      || !reg_mentioned_p (matrix, SET_SRC (pat)))
    return false;
  if (recog_memoized (insn) < 0)
    return true;
  extract_insn (insn);
  for (int i = 0; i < recog_data.n_operands; i++)
    if (strchr (recog_data.constraints[i], '&'))
      return true;
  return false;
}

/* Return true if X mentions MATRIX only for other columns than COLUMN.  */

static bool
other_columns_p (const_rtx x, rtx matrix, int column)
{
  subrtx_iterator::array_type array;
  FOR_EACH_SUBRTX (iter, array, x, NONCONST)
    {
      int first;
      if (SUBREG_P (*iter)
	  && vector_of (const_cast<rtx> (*iter), &first) == matrix
	  && GET_MODE_SIZE (GET_MODE (*iter)) <= 16
	  && first / 4 != column)
	iter.skip_subrtxes ();
      else if (*iter == matrix)
	return false;
    }
  return true;
}

/* INSN copies a quad into a column of a matrix.  Compute the quad there.  */

static bool
use_column (rtx_insn *insn)
{
  if (!NONDEBUG_INSN_P (insn) || GET_CODE (PATTERN (insn)) != SET)
    return false;
  rtx dest = SET_DEST (PATTERN (insn)), quad = SET_SRC (PATTERN (insn));
  int first;
  rtx matrix = SUBREG_P (dest) ? vector_of (dest, &first) : NULL_RTX;
  if (!matrix
      || GET_MODE (matrix) != V16SFmode
      || GET_MODE (dest) != V4SFmode
      || !REG_P (quad)
      || HARD_REGISTER_P (quad))
    return false;

  /* Everything about the quad must be in this block.  */
  basic_block bb = BLOCK_FOR_INSN (insn);
  if (bitmap_bit_p (df_get_live_in (bb), REGNO (quad))
      || bitmap_bit_p (df_get_live_out (bb), REGNO (quad)))
    return false;
  for (int i = 0; i < 2; i++)
    for (df_ref ref = i ? DF_REG_USE_CHAIN (REGNO (quad))
			: DF_REG_DEF_CHAIN (REGNO (quad));
	 ref; ref = DF_REF_NEXT_REG (ref))
      if (DF_REF_IS_ARTIFICIAL (ref)
	  || (NONDEBUG_INSN_P (DF_REF_INSN (ref)) && DF_REF_BB (ref) != bb))
	return false;

  /* Go back to the first instruction that sets the quad.  */
  rtx_insn *start = NULL, *clobber = NULL, *i;
  int remaining = 0;
  for (df_ref def = DF_REG_DEF_CHAIN (REGNO (quad)); def;
       def = DF_REF_NEXT_REG (def))
    remaining++;
  auto_vec<rtx_insn *> changes;
  for (i = PREV_INSN (insn); i != PREV_INSN (BB_HEAD (bb)); i = PREV_INSN (i))
    {
      if (!NONDEBUG_INSN_P (i))
	continue;
      if (CALL_P (i))
	return false;
      if (reg_mentioned_p (quad, PATTERN (i)))
	{
	  changes.safe_push (i);
	  if (reg_set_p (quad, i) && --remaining == 0)
	    {
	      if (reg_mentioned_p (matrix, PATTERN (i))
		  && (clobber
		      || !other_columns_p (PATTERN (i), matrix, first / 4)))
		return false;
	      start = i;
	      break;
	    }
	}
      if (!reg_mentioned_p (matrix, PATTERN (i)))
	continue;
      if (clobber)
	return false;
      if (GET_CODE (PATTERN (i)) == CLOBBER)
	{
	  if (!rtx_equal_p (XEXP (PATTERN (i), 0), matrix))
	    return false;
	  clobber = i;
	  continue;
	}
      if (!other_columns_p (PATTERN (i), matrix, first / 4))
	return false;
    }
  if (!start)
    return false;

  /* After INSN, the column must keep its value as long as the quad is used.  */
  bool changed_p = false;
  for (i = NEXT_INSN (insn); i != NEXT_INSN (BB_END (bb)); i = NEXT_INSN (i))
    {
      if (!NONDEBUG_INSN_P (i))
	continue;
      if (reg_mentioned_p (quad, PATTERN (i)))
	{
	  if (changed_p || reg_set_p (quad, i))
	    return false;
	  changes.safe_push (i);
	}
      if (reg_set_p (matrix, i))
	{
	  int other;
	  if (GET_CODE (PATTERN (i)) != SET
	      || !SUBREG_P (SET_DEST (PATTERN (i)))
	      || vector_of (SET_DEST (PATTERN (i)), &other) != matrix
	      || other / 4 == first / 4)
	    changed_p = true;
	}
    }

  for (rtx_insn *c : changes)
    {
      if (GET_CODE (PATTERN (c)) == CLOBBER)
	{
	  if (c != start)
	    {
	      cancel_changes (0);
	      return false;
	    }
	  continue;
	}
      rtx x = copy_rtx (simplify_replace_rtx (PATTERN (c), quad, dest));
      if (reg_mentioned_p (quad, x))
	{
	  cancel_changes (0);
	  return false;
	}
      validate_change (c, &PATTERN (c), x, true);
    }
  if (!verify_changes (0))
    {
      cancel_changes (0);
      return false;
    }
  for (rtx_insn *c : changes)
    if (GET_CODE (PATTERN (c)) != CLOBBER && conflict_p (c, matrix))
      {
	cancel_changes (0);
	return false;
      }
  confirm_change_group ();

  if (dump_file)
    fprintf (dump_file, "r%d is now column %d of r%d.\n", REGNO (quad),
	     first / 4, REGNO (matrix));
  for (rtx_insn *c : changes)
    if (rtx note = find_reg_equal_equiv_note (c))
      remove_note (c, note);
  forget_debug_uses (quad);
  if (clobber)
    {
      emit_insn_before (gen_rtx_CLOBBER (VOIDmode, matrix), start);
      delete_insn (clobber);
    }
  if (GET_CODE (PATTERN (start)) == CLOBBER)
    delete_insn (start);
  delete_insn (insn);
  return true;
}

const pass_data pass_data_mips_vfpu_columns =
{
  RTL_PASS, /* type */
  "vfpu_columns", /* name */
  OPTGROUP_NONE, /* optinfo_flags */
  TV_MACH_DEP, /* tv_id */
  0, /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  TODO_df_finish, /* todo_flags_finish */
};

class pass_mips_vfpu_columns : public rtl_opt_pass
{
public:
  pass_mips_vfpu_columns (gcc::context *ctxt)
    : rtl_opt_pass (pass_data_mips_vfpu_columns, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 0 && TARGET_VFPU;
  }
  unsigned int execute (function *) final override;
};

unsigned int
pass_mips_vfpu_columns::execute (function *fn)
{
  basic_block bb;
  df_analyze ();
  FOR_EACH_BB_FN (bb, fn)
    {
      rtx_insn *insn, *next;
      FOR_BB_INSNS_SAFE (bb, insn, next)
	use_column (insn);
    }
  return 0;
}

} // anon namespace

rtl_opt_pass *
make_pass_mips_vfpu_lanes (gcc::context *ctxt)
{
  return new pass_mips_vfpu_lanes (ctxt);
}

rtl_opt_pass *
make_pass_mips_vfpu_columns (gcc::context *ctxt)
{
  return new pass_mips_vfpu_columns (ctxt);
}
