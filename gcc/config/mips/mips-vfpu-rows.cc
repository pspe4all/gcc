/* Rows of matrices for the VFPU of the PSP's Allegrex.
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

/* The register allocator wants values in consecutive registers.  In the VFPU
   the columns of a matrix are that, and its rows aren't, so the allocator
   only knows columns.  But the instructions can read and write rows as well.
   This pass makes them do it, while the allocator still sees whole matrices:

   1. Four aligned loads of numbers that go across become the load of a quad.

   2. When a vector takes the same lane of several vectors, such as
      { a[1], b[1], c[1], d[1] }, these become the columns of a new matrix,
      and the vector is a row of it.

   3. An instruction that reads a copy of a row reads the row itself.

   4. An instruction whose result goes into a row writes it there.

   It runs after the combiner, which knows the ordinary forms of the
   instructions better.  */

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
#include "cfganal.h"
#include "cfgbuild.h"
#include "emit-rtl.h"
#include "recog.h"
#include "insn-attr.h"
#include "explow.h"
#include "expr.h"
#include "rtl-iter.h"
#include "tree-pass.h"
#include "context.h"

namespace {

/* ---------------------------------------------------------------------
   Instructions that can have rows
   --------------------------------------------------------------------- */

/* An instruction, as the patterns *vfpu_rows... describe it.  */
struct row_insn
{
  /* The instruction that gives the template.  */
  int icode;
  /* The result can't share a register with the operands.  */
  bool apart_p;
  rtx dest;
  /* The row of DEST, or -1.  BASE gives the other rows.  */
  int dest_row;
  rtx base;
  int nregs;
  rtx reg[2];
  int row[2];
  rtx constant[2];
};

/* Return true if X is a VFPU quad in a pseudo, or part of one.  */

static bool
quad_p (rtx x)
{
  return GET_MODE (x) == V4SFmode && register_operand (x, V4SFmode);
}

/* Describe INSN in *R.  Return false if it can't have rows.  */

static bool
parse_insn (rtx_insn *insn, row_insn *r)
{
  rtx pat = PATTERN (insn);
  if (GET_CODE (pat) != SET)
    return false;
  rtx src = SET_SRC (pat);
  int unspec = GET_CODE (src) == UNSPEC ? XINT (src, 1) : -1;

  r->dest = SET_DEST (pat);
  if (!register_operand (r->dest, VOIDmode))
    return false;
  r->dest_row = -1;
  r->base = NULL_RTX;
  r->nregs = 1;
  r->reg[1] = NULL_RTX;
  r->row[0] = r->row[1] = -1;
  r->constant[0] = r->constant[1] = const0_rtx;
  r->apart_p = false;

  if (unspec == UNSPEC_VFPU_ROWS || unspec == UNSPEC_VFPU_ROWS_APART)
    {
      bool setrow_p = GET_MODE (r->dest) == V16SFmode;
      r->nregs = XVECLEN (src, 0) - 4 - setrow_p;
      r->icode = INTVAL (XVECEXP (src, 0, r->nregs + 2));
      int rows = INTVAL (XVECEXP (src, 0, r->nregs + 3));
      for (int i = 0; i < r->nregs; i++)
	{
	  r->reg[i] = XVECEXP (src, 0, i);
	  if (GET_MODE (r->reg[i]) == V16SFmode
	      && insn_data[r->icode].operand[i + 1].mode == V4SFmode)
	    r->row[i] = (rows >> (2 * i + 2)) & 3;
	}
      r->constant[0] = XVECEXP (src, 0, r->nregs);
      r->constant[1] = XVECEXP (src, 0, r->nregs + 1);
      r->apart_p = unspec == UNSPEC_VFPU_ROWS_APART;
      if (setrow_p)
	{
	  r->dest_row = rows & 3;
	  r->base = XVECEXP (src, 0, r->nregs + 4);
	}
      return true;
    }

  if (unspec == UNSPEC_VFPU_GETROW)
    {
      r->icode = CODE_FOR_vfpu_vmov_q;
      r->reg[0] = XVECEXP (src, 0, 0);
      r->row[0] = INTVAL (XVECEXP (src, 0, 1));
      return true;
    }

  if (unspec == UNSPEC_VFPU_SETROW)
    {
      r->icode = CODE_FOR_vfpu_vmov_q;
      r->base = XVECEXP (src, 0, 0);
      r->reg[0] = XVECEXP (src, 0, 1);
      r->dest_row = INTVAL (XVECEXP (src, 0, 2));
      return quad_p (r->reg[0]);
    }

  if (quad_p (r->dest) && quad_p (src))
    {
      r->icode = CODE_FOR_vfpu_vmov_q;
      r->reg[0] = src;
      return true;
    }

  r->icode = recog_memoized (insn);
  if (r->icode < 0)
    return false;
  enum attr_vfpu_row kind = get_attr_vfpu_row (insn);
  if (kind == VFPU_ROW_NO)
    return false;
  r->apart_p = kind == VFPU_ROW_APART;
  if (unspec == UNSPEC_VFPU_LANES
      && mips_vfpu_op_repeated_p (INTVAL (XVECEXP (src, 0,
						   XVECLEN (src, 0) - 2))))
    r->apart_p = true;
  if (unspec == UNSPEC_VFPU_SAT0 || unspec == UNSPEC_VFPU_SAT1
      || unspec == UNSPEC_VFPU_SGN || unspec == UNSPEC_VFPU_OCP)
    r->apart_p = false;

  extract_insn (insn);
  int n = recog_data.n_operands;
  r->nregs = 0;
  for (int i = 1; i < n; i++)
    {
      rtx x = recog_data.operand[i];
      if (REG_P (x) || SUBREG_P (x))
	{
	  /* The registers come first.  */
	  if (r->nregs != i - 1 || r->nregs == 2)
	    return false;
	  r->reg[r->nregs++] = x;
	}
      else if (i - 1 - r->nregs < 2)
	r->constant[i - 1 - r->nregs] = x;
      else
	return false;
    }
  return r->nregs > 0;
}

/* Return the pattern of R, or null if there isn't any.  */

static rtx
build_insn (const row_insn &r)
{
  int rows = 0, n = 0;
  bool row_p = r.dest_row >= 0;
  rtx v[8];

  for (int i = 0; i < r.nregs; i++)
    {
      row_p |= r.row[i] >= 0;
      if (r.row[i] >= 0)
	rows |= r.row[i] << (2 * i + 2);
      /* The result goes to the registers of BASE.  */
      if (r.apart_p
	  && r.base
	  && (reg_overlap_mentioned_p (r.base, r.reg[i])
	      || reg_overlap_mentioned_p (r.dest, r.reg[i])))
	return NULL_RTX;
      v[n++] = copy_rtx (r.reg[i]);
    }
  if (!row_p)
    return NULL_RTX;
  if (r.icode == CODE_FOR_vfpu_vmov_q && r.dest_row < 0)
    return gen_rtx_SET (r.dest,
			gen_rtx_UNSPEC (V4SFmode,
					gen_rtvec (2, v[0], GEN_INT (r.row[0])),
					UNSPEC_VFPU_GETROW));
  if (r.dest_row >= 0)
    rows |= r.dest_row;
  v[n++] = r.constant[0];
  v[n++] = r.constant[1];
  v[n++] = GEN_INT (r.icode);
  v[n++] = GEN_INT (rows);
  if (r.dest_row >= 0)
    v[n++] = copy_rtx (r.base);
  return gen_rtx_SET (r.dest,
		      gen_rtx_UNSPEC (GET_MODE (r.dest), gen_rtvec_v (n, v),
				      r.apart_p ? UNSPEC_VFPU_ROWS_APART
				      : UNSPEC_VFPU_ROWS));
}

/* ---------------------------------------------------------------------
   Registers
   --------------------------------------------------------------------- */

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

/* Store the instructions that use REG in USES, without the debugging ones.
   Return false if there are other uses.  */

static bool
get_uses (rtx reg, auto_vec<rtx_insn *> &uses)
{
  for (df_ref use = DF_REG_USE_CHAIN (REGNO (reg)); use;
       use = DF_REF_NEXT_REG (use))
    {
      if (DF_REF_IS_ARTIFICIAL (use))
	return false;
      rtx_insn *insn = DF_REF_INSN (use);
      if (NONDEBUG_INSN_P (insn) && !uses.contains (insn))
	uses.safe_push (insn);
    }
  return true;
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

/* Remove the note of INSN that gives the value of its result.  */

static void
remove_value_note (rtx_insn *insn)
{
  if (rtx note = find_reg_equal_equiv_note (insn))
    remove_note (insn, note);
}

/* Return true if a call is between FROM and TO, in the same block, or if TO
   doesn't come after FROM.  */

static bool
call_between_p (rtx_insn *from, rtx_insn *to)
{
  if (BLOCK_FOR_INSN (from) != BLOCK_FOR_INSN (to))
    return true;
  rtx_insn *end = NEXT_INSN (BB_END (BLOCK_FOR_INSN (from)));
  for (rtx_insn *insn = NEXT_INSN (from); insn != end; insn = NEXT_INSN (insn))
    {
      if (insn == to)
	return false;
      if (CALL_P (insn))
	return true;
    }
  return true;
}

/* If X is a lane of a register of mode MODE, return the register and set *LANE
   to the number of the lane.  */

static rtx
lane_of (rtx x, machine_mode mode, int *lane)
{
  if (GET_CODE (x) != SUBREG
      || GET_MODE (x) != SFmode
      || !REG_P (SUBREG_REG (x))
      || HARD_REGISTER_P (SUBREG_REG (x))
      || GET_MODE (SUBREG_REG (x)) != mode)
    return NULL_RTX;
  *lane = SUBREG_BYTE (x).to_constant () / 4;
  return SUBREG_REG (x);
}

/* If number X is only a lane of a quad, or only goes into one, return the
   quad and set *LANE to the number of the lane.  */

static rtx
destination_lane (rtx x, int *lane)
{
  if (REG_P (x) && single_def (x))
    {
      auto_vec<rtx_insn *> uses;
      if (!get_uses (x, uses)
	  || uses.length () != 1
	  || GET_CODE (PATTERN (uses[0])) != SET
	  || SET_SRC (PATTERN (uses[0])) != x)
	return NULL_RTX;
      x = SET_DEST (PATTERN (uses[0]));
    }
  return lane_of (x, V4SFmode, lane);
}

/* ---------------------------------------------------------------------
   The pass
   --------------------------------------------------------------------- */

/* Lane LANE of register REG, or of column COLUMN of REG if it is a matrix.  */
struct lane_source
{
  rtx reg;
  int column;
  int lane;
};

/* A new matrix: the registers that become its columns.  */
struct group
{
  rtx matrix;
  rtx column[4];
  /* The place of the group, if it stays in one block.  */
  basic_block bb;
  int first, last;
  bool ok_p;
};

/* A vector that is a row of a matrix.  */
struct gather
{
  rtx reg;
  /* The instructions that make it.  */
  rtx_insn *def[4];
  rtx_insn *full_def, *clobber, *last;
  /* The group, or -1 if the matrix exists already.  */
  int group;
  rtx matrix;
  int row;
  /* The columns that give the lanes, -1 for a lane that keeps its
     instruction or its constant.  */
  int column[4];
  /* Where the lane that isn't in the row comes from, if G is a
     permutation.  */
  lane_source other;
};

/* The most matrices that may be live at a time.  */
const int max_matrices = 5;

class rows_pass
{
public:
  rows_pass (function *fn) : m_fn (fn) {}
  void run ();

private:
  bool stable_p (rtx);
  bool load_quads (basic_block);
  bool trace_lane (rtx, lane_source *, int);
  bool trace_reg (rtx, int, lane_source *, int);
  bool find_gather (rtx, gather *);
  bool assign_columns (gather *, lane_source *, bool *);
  bool check_group (group &);
  bool replace_columns (group &);
  void make_matrix (group &);
  rtx place (rtx);
  void rewrite_gather (gather &);
  bool forward_row (rtx_insn *);
  bool write_row (rtx_insn *);
  void free_chain (rtx_insn *);

  function *m_fn;
  auto_vec<group> m_groups;
  auto_vec<gather> m_gathers;
  /* For each register, its place in a group: 4 * group + column.  */
  hash_map<int_hash<int, -1, -2>, int> m_place;
  /* The answers of stable_p.  */
  hash_map<int_hash<int, -1, -2>, bool> m_stable;
};

/* Return true if all the uses of REG see the same value: a single definition,
   or several in a block, before the first use.  */

bool
rows_pass::stable_p (rtx reg)
{
  if (HARD_REGISTER_P (reg) || DF_REG_DEF_COUNT (REGNO (reg)) == 0)
    return false;
  if (DF_REG_DEF_COUNT (REGNO (reg)) == 1)
    return single_def (reg) != NULL;
  bool existed;
  bool &answer = m_stable.get_or_insert (REGNO (reg), &existed);
  if (existed)
    return answer;
  answer = false;

  basic_block bb = NULL;
  int count = 0;
  for (df_ref def = DF_REG_DEF_CHAIN (REGNO (reg)); def;
       def = DF_REF_NEXT_REG (def))
    {
      if (DF_REF_IS_ARTIFICIAL (def)
	  || (bb && DF_REF_BB (def) != bb)
	  || DF_REF_FLAGS_IS_SET (def, DF_REF_CONDITIONAL))
	return false;
      bb = DF_REF_BB (def);
      count++;
    }
  rtx_insn *insn;
  FOR_BB_INSNS (bb, insn)
    {
      if (!NONDEBUG_INSN_P (insn))
	continue;
      bool set_p = reg_set_p (reg, insn);
      if (set_p)
	{
	  rtx set = single_set (insn);
	  if (set && reg_mentioned_p (reg, SET_SRC (set)))
	    return false;
	  count--;
	  if (count == 0)
	    break;
	}
      else if (reg_mentioned_p (reg, PATTERN (insn)))
	return false;
    }
  if (count == 0)
    answer = true;
  return answer;
}

/* The optimizers of trees turn the load of a vector whose lanes only have
   separate uses into loads of the lanes.  Where the lanes of several such
   vectors go across, into four vectors, load the quads again.  */

bool
rows_pass::load_quads (basic_block bb)
{
  struct load
  {
    rtx_insn *insn;
    rtx base;
    HOST_WIDE_INT offset;
    /* The number goes into this lane of this quad.  */
    rtx dest;
    int lane;
  };
  struct quad
  {
    /* One can miss: its insn is null then.  */
    load part[4];
    rtx_insn *first;
    rtx mem;
  };
  const unsigned int max_loads = 256;
  auto_vec<load, 64> loads;
  auto_vec<quad, 16> quads;
  rtx_insn *insn;

  FOR_BB_INSNS (bb, insn)
    {
      if (!NONDEBUG_INSN_P (insn) || GET_CODE (PATTERN (insn)) != SET)
	continue;
      rtx pat = PATTERN (insn);
      if (!MEM_P (SET_SRC (pat))
	  || GET_MODE (SET_SRC (pat)) != SFmode
	  || MEM_VOLATILE_P (SET_SRC (pat)))
	continue;

      load last;
      last.dest = destination_lane (SET_DEST (pat), &last.lane);
      if (!last.dest)
	continue;
      poly_int64 offset;
      last.insn = insn;
      last.base = strip_offset (XEXP (SET_SRC (pat), 0), &offset);
      last.offset = offset.to_constant ();
      loads.safe_push (last);
      if (loads.length () == max_loads)
	break;
    }

  /* The first number of a quad tells whether the quad is aligned, and so
     whether reading a number that isn't used is safe.  */
  auto_vec<bool, 64> used;
  used.safe_grow_cleared (loads.length ());
  for (unsigned int l = 0; l < loads.length (); l++)
    {
      if (used[l] || MEM_ALIGN (SET_SRC (PATTERN (loads[l].insn))) < 128)
	continue;

      quad q;
      unsigned int found[4], n = 1, first = l;
      q.part[0] = loads[l];
      found[0] = l;
      for (int i = 1; i < 4; i++)
	{
	  /* The nearest one.  */
	  int best = -1;
	  for (unsigned int j = 0; j < loads.length (); j++)
	    if (!used[j]
		&& loads[j].offset == loads[l].offset + 4 * i
		&& loads[j].lane == loads[l].lane
		&& rtx_equal_p (loads[j].base, loads[l].base)
		&& (best < 0 || abs ((int) (j - l)) < abs (best - (int) l)))
	      best = j;
	  q.part[i].insn = NULL;
	  if (best >= 0)
	    {
	      q.part[i] = loads[best];
	      found[n++] = best;
	      first = MIN (first, (unsigned int) best);
	    }
	}
      if (n < 3)
	continue;

      /* The quad is loaded at the place of the first of them, so the others
	 must not change before their own load.  */
      q.first = loads[first].insn;
      bool ok = true;
      for (int i = 0; ok && i < 4; i++)
	{
	  if (!q.part[i].insn)
	    continue;
	  for (int j = 0; j < i; j++)
	    ok &= (!q.part[j].insn
		   || REGNO (q.part[i].dest) != REGNO (q.part[j].dest));
	  if (ok && q.part[i].insn != q.first)
	    ok = !modified_between_p (SET_SRC (PATTERN (q.part[i].insn)),
				      q.first, q.part[i].insn);
	}
      if (!ok)
	continue;
      q.mem = adjust_address (SET_SRC (PATTERN (q.part[0].insn)), V4SFmode, 0);
      if (!memory_operand (q.mem, V4SFmode))
	continue;
      quads.safe_push (q);
      for (unsigned int i = 0; i < n; i++)
	used[found[i]] = true;
    }

  bool changed = false;
  for (quad &q : quads)
    {
      /* Three lanes at least of the four vectors.  */
      int same = 0;
      for (quad &other : quads)
	{
	  bool same_p = true;
	  for (int i = 0; i < 4; i++)
	    if (q.part[i].insn && other.part[i].insn)
	      same_p &= (REGNO (q.part[i].dest)
			 == REGNO (other.part[i].dest));
	    else
	      same_p &= !q.part[i].insn && !other.part[i].insn;
	  same += same_p;
	}
      if (same < 3)
	continue;

      rtx reg = gen_reg_rtx (V4SFmode);
      emit_insn_before_setloc (gen_rtx_SET (reg, q.mem), q.first,
			       INSN_LOCATION (q.first));
      for (int i = 0; i < 4; i++)
	{
	  rtx_insn *x = q.part[i].insn;
	  if (!x)
	    continue;
	  remove_value_note (x);
	  bool done = validate_change (x, &SET_SRC (PATTERN (x)),
				       simplify_gen_subreg (SFmode, reg,
							    V4SFmode, 4 * i),
				       false);
	  gcc_assert (done);
	}
      if (dump_file)
	fprintf (dump_file, "Quad r%d is loaded before insn %d.\n",
		 REGNO (reg), INSN_UID (q.first));
      changed = true;
    }
  return changed;
}

/* Find where lane LANE of quad REG comes from.  */

bool
rows_pass::trace_reg (rtx reg, int lane, lane_source *source, int depth)
{
  if (!stable_p (reg))
    return false;
  rtx_insn *def = single_def (reg);
  if (def && depth < 6)
    {
      rtx src = SET_SRC (PATTERN (def));
      if (GET_CODE (src) == VEC_SELECT && GET_CODE (XEXP (src, 1)) == PARALLEL)
	{
	  rtx x = XEXP (src, 0);
	  int n = INTVAL (XVECEXP (XEXP (src, 1), 0, lane));
	  if (GET_CODE (x) == VEC_CONCAT)
	    x = XEXP (x, n >> 2);
	  if (REG_P (x) && !HARD_REGISTER_P (x) && GET_MODE (x) == V4SFmode)
	    return trace_reg (x, n & 3, source, depth + 1);
	}
    }
  source->reg = reg;
  source->column = -1;
  source->lane = lane;
  return true;
}

/* Find the lane of a register that number X copies.  */

bool
rows_pass::trace_lane (rtx x, lane_source *source, int depth)
{
  int lane;
  rtx reg = lane_of (x, V4SFmode, &lane);
  if (reg)
    return trace_reg (reg, lane, source, depth);
  reg = lane_of (x, V16SFmode, &lane);
  if (reg)
    {
      if (!stable_p (reg))
	return false;
      source->reg = reg;
      source->column = lane >> 2;
      source->lane = lane & 3;
      return true;
    }
  if (REG_P (x) && !HARD_REGISTER_P (x) && depth < 6)
    if (rtx_insn *def = single_def (x))
      return trace_lane (SET_SRC (PATTERN (def)), source, depth + 1);
  return false;
}

/* Give a column to the lanes of G, which take lane G->row of SOURCES.
   USE_P tells which lanes do.  */

bool
rows_pass::assign_columns (gather *g, lane_source *sources, bool *use_p)
{
  /* All the columns of a matrix that exists.  */
  int first = -1;
  for (int i = 0; i < 4; i++)
    if (use_p[i] && first < 0)
      first = i;
  if (sources[first].column >= 0)
    {
      for (int i = 0; i < 4; i++)
	if (use_p[i])
	  {
	    if (sources[i].reg != sources[first].reg)
	      return false;
	    g->column[i] = sources[i].column;
	  }
      g->group = -1;
      g->matrix = sources[first].reg;
      return true;
    }

  int index = -1;
  for (int i = 0; i < 4; i++)
    if (use_p[i])
      {
	if (sources[i].column >= 0)
	  return false;
	if (int *p = m_place.get (REGNO (sources[i].reg)))
	  {
	    if (index >= 0 && index != *p / 4)
	      return false;
	    index = *p / 4;
	  }
      }

  rtx column[4] = { NULL_RTX, NULL_RTX, NULL_RTX, NULL_RTX };
  if (index >= 0)
    for (int i = 0; i < 4; i++)
      column[i] = m_groups[index].column[i];

  /* For a new matrix, take the places of the arguments if possible.  */
  int wanted[4] = { 0, 1, 2, 3 };
  if (index < 0)
    {
      int matrix = -1, seen = 0, places[4];
      bool ok = true;
      for (int i = 0; i < 4 && ok; i++)
	if (use_p[i])
	  {
	    rtx_insn *def = single_def (sources[i].reg);
	    rtx src = def ? SET_SRC (PATTERN (def)) : NULL_RTX;
	    ok = src && REG_P (src) && VFPU_REG_P (REGNO (src));
	    if (!ok)
	      break;
	    int n = REGNO (src) - VFPU_REG_FIRST;
	    ok = matrix < 0 || matrix == n >> 4;
	    matrix = n >> 4;
	    places[i] = (n >> 2) & 3;
	    seen |= 1 << places[i];
	  }
      if (ok && seen)
	for (int i = 0; i < 4; i++)
	  if (use_p[i])
	    wanted[i] = places[i];
    }

  for (int i = 0; i < 4; i++)
    if (use_p[i])
      {
	rtx reg = sources[i].reg;
	int c;
	for (c = 0; c < 4; c++)
	  if (column[c] && REGNO (column[c]) == REGNO (reg))
	    break;
	if (c == 4)
	  {
	    c = wanted[i];
	    if (column[c])
	      for (c = 0; c < 4 && column[c]; c++)
		;
	    if (c == 4)
	      return false;
	    column[c] = reg;
	  }
	g->column[i] = c;
      }

  if (index < 0)
    {
      group n;
      n.matrix = NULL_RTX;
      n.ok_p = true;
      n.bb = NULL;
      n.first = n.last = 0;
      index = m_groups.length ();
      m_groups.safe_push (n);
    }
  for (int c = 0; c < 4; c++)
    {
      m_groups[index].column[c] = column[c];
      if (column[c])
	m_place.put (REGNO (column[c]), 4 * index + c);
    }
  g->group = index;
  return true;
}

/* If quad REG is made of the same lane of several vectors, describe it in *G
   and give these vectors a place in a matrix.  */

bool
rows_pass::find_gather (rtx reg, gather *g)
{
  if (!stable_p (reg))
    return false;

  lane_source sources[4];
  bool known_p[4] = { false, false, false, false };
  g->reg = reg;
  g->full_def = g->clobber = g->last = NULL;
  for (int i = 0; i < 4; i++)
    {
      g->def[i] = NULL;
      g->column[i] = -1;
    }

  if (rtx_insn *def = single_def (reg))
    {
      if (GET_CODE (SET_SRC (PATTERN (def))) != VEC_SELECT)
	return false;
      g->full_def = g->last = def;
      for (int i = 0; i < 4; i++)
	known_p[i] = (trace_reg (reg, i, &sources[i], 0)
		      && sources[i].reg != reg);
      if (!known_p[0] || !known_p[1] || !known_p[2] || !known_p[3])
	return false;
    }
  else
    {
      rtx_insn *insn;
      int count = DF_REG_DEF_COUNT (REGNO (reg));
      if (count > 6)
	return false;
      FOR_BB_INSNS (DF_REF_BB (DF_REG_DEF_CHAIN (REGNO (reg))), insn)
	{
	  if (!NONDEBUG_INSN_P (insn) || !reg_set_p (reg, insn))
	    continue;
	  rtx pat = PATTERN (insn);
	  int lane;
	  if (GET_CODE (pat) == CLOBBER && !g->last)
	    g->clobber = insn;
	  else if (GET_CODE (pat) != SET)
	    return false;
	  else if (rtx_equal_p (SET_DEST (pat), reg))
	    {
	      if (g->last || GET_CODE (SET_SRC (pat)) != CONST_VECTOR)
		return false;
	      g->full_def = insn;
	    }
	  else if (lane_of (SET_DEST (pat), V4SFmode, &lane) && !g->def[lane])
	    {
	      g->def[lane] = insn;
	      known_p[lane] = trace_lane (SET_SRC (pat), &sources[lane], 0);
	    }
	  else
	    return false;
	  if (GET_CODE (pat) == SET)
	    g->last = insn;
	  if (--count == 0)
	    break;
	}
      if (count || !g->last)
	return false;
      for (int i = 0; i < 4; i++)
	if (!g->def[i] && !g->full_def)
	  return false;
    }

  /* The row that gives most lanes, from at least three vectors.  */
  int best = 0;
  for (int row = 0; row < 4; row++)
    {
      int n = 0;
      for (int i = 0; i < 4; i++)
	{
	  bool new_p = known_p[i] && sources[i].lane == row;
	  for (int j = 0; j < i && new_p; j++)
	    new_p = !(known_p[j]
		      && sources[j].lane == row
		      && sources[j].reg == sources[i].reg
		      && sources[j].column == sources[i].column);
	  n += new_p;
	}
      if (n > best)
	{
	  best = n;
	  g->row = row;
	}
    }
  if (best < 3)
    return false;
  for (int i = 0; i < 4; i++)
    {
      known_p[i] &= sources[i].lane == g->row;
      if (!known_p[i])
	g->other = sources[i];
      /* A matrix can't have its own row as a column.  */
      if (known_p[i] && sources[i].reg == reg)
	return false;
    }
  return assign_columns (g, sources, known_p);
}

/* Return true if G can be made, because its matrix stays away from calls and
   there aren't too many matrices.  */

bool
rows_pass::check_group (group &g)
{
  basic_block bb;
  bool one_p = true;
  g.bb = NULL;

  FOR_EACH_BB_FN (bb, m_fn)
    {
      bool in_p = false, out_p = false, ref_p = false;
      for (int c = 0; c < 4; c++)
	if (g.column[c])
	  {
	    unsigned int regno = REGNO (g.column[c]);
	    in_p |= bitmap_bit_p (DF_LR_IN (bb), regno);
	    out_p |= bitmap_bit_p (DF_LR_OUT (bb), regno);
	  }
      if (!in_p && !out_p)
	for (int c = 0; c < 4 && !ref_p; c++)
	  if (g.column[c])
	    {
	      df_ref def = DF_REG_DEF_CHAIN (REGNO (g.column[c]));
	      ref_p = def && DF_REF_BB (def) == bb;
	    }
      if (!in_p && !out_p && !ref_p)
	continue;

      /* The first and last instructions of the block where it is live.  */
      rtx_insn *insn;
      int first = -1, last = -1;
      FOR_BB_INSNS (bb, insn)
	if (NONDEBUG_INSN_P (insn))
	  for (int c = 0; c < 4; c++)
	    if (g.column[c] && reg_mentioned_p (g.column[c], PATTERN (insn)))
	      {
		if (first < 0)
		  first = DF_INSN_LUID (insn);
		last = DF_INSN_LUID (insn);
	      }
      if (in_p)
	first = -1;
      if (out_p)
	last = INT_MAX;
      FOR_BB_INSNS (bb, insn)
	if (CALL_P (insn)
	    && DF_INSN_LUID (insn) > first
	    && DF_INSN_LUID (insn) < last)
	  return false;

      if (g.bb || in_p || out_p)
	one_p = false;
      g.bb = bb;
      g.first = first;
      g.last = last;

      int count = 1;
      for (group &other : m_groups)
	if (&other != &g
	    && other.matrix
	    && (!other.bb || !one_p
		|| (other.bb == bb && other.first < last
		    && other.last > first)))
	  count++;
      bitmap_iterator bi;
      unsigned int regno;
      EXECUTE_IF_SET_IN_BITMAP (DF_LR_IN (bb), FIRST_PSEUDO_REGISTER, regno, bi)
	if (regno_reg_rtx[regno]
	    && GET_MODE_SIZE (GET_MODE (regno_reg_rtx[regno])) == 64)
	  count++;
      if (count > max_matrices)
	return false;
    }
  if (!one_p)
    g.bb = NULL;
  return true;
}

/* Replace the registers of G by columns of its matrix everywhere.  Return
   false, and change nothing, if an instruction doesn't like it.  */

bool
rows_pass::replace_columns (group &g)
{
  auto_vec<rtx_insn *, 32> insns;
  for (int c = 0; c < 4; c++)
    if (g.column[c])
      {
	unsigned int regno = REGNO (g.column[c]);
	for (int uses_p = 0; uses_p < 2; uses_p++)
	  for (df_ref ref = (uses_p ? DF_REG_USE_CHAIN (regno)
			     : DF_REG_DEF_CHAIN (regno));
	       ref; ref = DF_REF_NEXT_REG (ref))
	    {
	      if (DF_REF_IS_ARTIFICIAL (ref))
		return false;
	      if (!insns.contains (DF_REF_INSN (ref)))
		insns.safe_push (DF_REF_INSN (ref));
	    }
      }

  auto_vec<rtx_insn *, 4> clobbers;
  for (rtx_insn *insn : insns)
    {
      if (GET_CODE (PATTERN (insn)) == CLOBBER)
	{
	  clobbers.safe_push (insn);
	  continue;
	}
      auto_vec<rtx *, 8> locs;
      subrtx_ptr_iterator::array_type array;
      FOR_EACH_SUBRTX_PTR (iter, array, &PATTERN (insn), NONCONST)
	{
	  rtx x = **iter;
	  rtx reg = SUBREG_P (x) ? SUBREG_REG (x) : x;
	  int *p = REG_P (reg) ? m_place.get (REGNO (reg)) : NULL;
	  if (!p || &m_groups[*p / 4] != &g)
	    continue;
	  locs.safe_push (*iter);
	  iter.skip_subrtxes ();
	}
      for (rtx *loc : locs)
	{
	  rtx x = *loc;
	  poly_uint64 byte = 0;
	  if (SUBREG_P (x))
	    byte = SUBREG_BYTE (x), x = SUBREG_REG (x);
	  byte += 16 * (*m_place.get (REGNO (x)) & 3);
	  rtx y = simplify_gen_subreg (GET_MODE (*loc), g.matrix, V16SFmode,
				       byte);
	  if (!y)
	    {
	      cancel_changes (0);
	      return false;
	    }
	  validate_unshare_change (insn, loc, y, true);
	}
    }
  if (!apply_change_group ())
    return false;
  for (rtx_insn *insn : insns)
    remove_value_note (insn);
  for (rtx_insn *insn : clobbers)
    delete_insn (insn);
  return true;
}

/* Tell the data flow where the matrix of G begins.  If the arguments of the
   function are its columns, copy them together.  */

void
rows_pass::make_matrix (group &g)
{
  basic_block bb = NULL;
  auto_vec<rtx_insn *, 8> defs;
  for (df_ref def = DF_REG_DEF_CHAIN (REGNO (g.matrix)); def;
       def = DF_REF_NEXT_REG (def))
    {
      bb = (bb ? nearest_common_dominator (CDI_DOMINATORS, bb, DF_REF_BB (def))
	    : DF_REF_BB (def));
      defs.safe_push (DF_REF_INSN (def));
    }

  rtx_insn *insn, *first = NULL;
  FOR_BB_INSNS (bb, insn)
    if (defs.contains (insn))
      {
	first = insn;
	break;
      }

  /* The copies of the arguments follow each other.  */
  int hard = -1, count = 0;
  auto_vec<rtx_insn *, 4> copies;
  if (first && bb == single_succ (ENTRY_BLOCK_PTR_FOR_FN (m_fn)))
    for (insn = first; insn != NEXT_INSN (BB_END (bb)); insn = NEXT_INSN (insn))
      {
	if (!NONDEBUG_INSN_P (insn))
	  continue;
	rtx set = GET_CODE (PATTERN (insn)) == SET ? PATTERN (insn) : NULL_RTX;
	if (!set || !REG_P (SET_SRC (set))
	    || !HARD_REGISTER_P (SET_SRC (set)))
	  break;
	if (!defs.contains (insn))
	  continue;
	rtx dest = SET_DEST (set);
	int n = REGNO (SET_SRC (set)) - VFPU_REG_FIRST;
	if (!VFPU_REG_P (REGNO (SET_SRC (set)))
	    || GET_MODE (dest) != V4SFmode
	    || !SUBREG_P (dest)
	    || (hard >= 0 && n >> 4 != hard)
	    || maybe_ne (SUBREG_BYTE (dest), (n & 15) * 4U))
	  break;
	hard = n >> 4;
	copies.safe_push (insn);
	count++;
      }
  if (count >= 3)
    {
      rtx src = gen_rtx_REG (V16SFmode, VFPU_REG_FIRST + 16 * hard);
      emit_insn_before (gen_rtx_SET (g.matrix, src), copies[0]);
      for (rtx_insn *x : copies)
	delete_insn (x);
      return;
    }

  rtx clobber = gen_rtx_CLOBBER (VOIDmode, g.matrix);
  if (first)
    emit_insn_before (clobber, first);
  else
    {
      insn = BB_END (bb);
      if (control_flow_insn_p (insn))
	emit_insn_before (clobber, insn);
      else
	emit_insn_after (clobber, insn);
    }
}

/* Return what quad REG has become.  */

rtx
rows_pass::place (rtx reg)
{
  int *p = m_place.get (REGNO (reg));
  if (!p || !m_groups[*p / 4].matrix)
    return reg;
  return simplify_gen_subreg (V4SFmode, m_groups[*p / 4].matrix, V16SFmode,
			      16 * (*p & 3));
}

/* Make the vector of G from a row of its matrix.  */

void
rows_pass::rewrite_gather (gather &g)
{
  rtx matrix = g.group >= 0 ? m_groups[g.group].matrix : g.matrix;
  rtx dest = place (g.reg);
  rtx row = gen_rtx_UNSPEC (V4SFmode, gen_rtvec (2, matrix, GEN_INT (g.row)),
			    UNSPEC_VFPU_GETROW);
  bool identity_p = true;
  int spare = -1;
  for (int i = 0; i < 4; i++)
    if (g.column[i] < 0)
      spare = i;
    else if (g.column[i] != i)
      identity_p = false;

  start_sequence ();
  if (identity_p)
    emit_insn (gen_rtx_SET (dest, row));
  else
    {
      rtx x = gen_reg_rtx (V4SFmode);
      rtvec v = rtvec_alloc (4);
      emit_insn (gen_rtx_SET (x, row));
      for (int i = 0; i < 4; i++)
	RTVEC_ELT (v, i) = GEN_INT (g.column[i] < 0 ? i : g.column[i]);
      emit_insn (gen_rtx_SET (dest,
			      gen_rtx_VEC_SELECT
			      (V4SFmode, x, gen_rtx_PARALLEL (VOIDmode, v))));
    }
  /* The lane that comes from elsewhere.  */
  if (spare >= 0)
    {
      rtx x;
      if (g.def[spare])
	x = SET_SRC (PATTERN (g.def[spare]));
      else if (GET_CODE (SET_SRC (PATTERN (g.full_def))) == CONST_VECTOR)
	x = CONST_VECTOR_ELT (SET_SRC (PATTERN (g.full_def)), spare);
      else
	x = simplify_gen_subreg (SFmode, place (g.other.reg), V4SFmode,
				 4 * g.other.lane);
      emit_move_insn (simplify_gen_subreg (SFmode, dest, V4SFmode, 4 * spare),
		      copy_rtx (x));
    }
  rtx_insn *seq = end_sequence ();
  emit_insn_after_setloc (seq, g.last, INSN_LOCATION (g.last));

  for (int i = 0; i < 4; i++)
    if (g.def[i])
      delete_insn (g.def[i]);
  if (g.full_def)
    delete_insn (g.full_def);
  /* replace_columns removed the clobber of a register that it replaced.  */
  if (g.clobber && !g.clobber->deleted ())
    delete_insn (g.clobber);
  if (dump_file)
    fprintf (dump_file, "r%d is row %d of r%d%s.\n", REGNO (g.reg), g.row,
	     REGNO (matrix), identity_p ? "" : ", permuted");
}

/* INSN copies a row.  Make its users read the row itself.  */

bool
rows_pass::forward_row (rtx_insn *insn)
{
  rtx set = PATTERN (insn);
  rtx reg = SET_DEST (set);
  rtx matrix = XVECEXP (SET_SRC (set), 0, 0);
  int row = INTVAL (XVECEXP (SET_SRC (set), 0, 1));
  if (!REG_P (reg)
      || HARD_REGISTER_P (reg)
      || !REG_P (matrix)
      || HARD_REGISTER_P (matrix)
      || single_def (reg) != insn)
    return false;

  auto_vec<rtx_insn *> uses;
  if (!get_uses (reg, uses) || uses.is_empty () || uses.length () > 8)
    return false;
  for (rtx_insn *use : uses)
    if (call_between_p (insn, use) || reg_set_between_p (matrix, insn, use))
      return false;

  for (rtx_insn *use : uses)
    {
      row_insn r;
      rtx pat = PATTERN (use);
      if (GET_CODE (pat) == SET
	  && MEM_P (SET_DEST (pat))
	  && rtx_equal_p (SET_SRC (pat), reg)
	  && !reg_mentioned_p (reg, SET_DEST (pat)))
	validate_change (use, &SET_SRC (pat), copy_rtx (SET_SRC (set)), true);
      else
	{
	  /* Its lanes are lanes of the matrix.  */
	  auto_vec<rtx *, 8> locs;
	  subrtx_ptr_iterator::array_type array;
	  FOR_EACH_SUBRTX_PTR (iter, array, &PATTERN (use), NONCONST)
	    if (SUBREG_P (**iter) && SUBREG_REG (**iter) == reg)
	      {
		int lane;
		if (!lane_of (**iter, V4SFmode, &lane))
		  {
		    cancel_changes (0);
		    return false;
		  }
		locs.safe_push (*iter);
		iter.skip_subrtxes ();
	      }
	  if (!locs.is_empty ())
	    {
	      /* Not both forms in the same instruction.  */
	      if (count_occurrences (PATTERN (use), reg, 0)
		  != (int) locs.length ())
		{
		  cancel_changes (0);
		  return false;
		}
	      for (rtx *loc : locs)
		{
		  int lane;
		  lane_of (*loc, V4SFmode, &lane);
		  rtx x = simplify_gen_subreg (SFmode, matrix, V16SFmode,
					       16 * lane + 4 * row);
		  validate_change (use, loc, x, true);
		}
	      continue;
	    }
	  if (!parse_insn (use, &r))
	    {
	      cancel_changes (0);
	      return false;
	    }
	  int found = 0;
	  for (int i = 0; i < r.nregs; i++)
	    if (r.reg[i] == reg)
	      {
		r.reg[i] = matrix;
		r.row[i] = row;
		found++;
	      }
	  rtx x = found ? build_insn (r) : NULL_RTX;
	  if (!x || reg_mentioned_p (reg, x))
	    {
	      cancel_changes (0);
	      return false;
	    }
	  validate_change (use, &PATTERN (use), x, true);
	}
    }
  if (!apply_change_group ())
    return false;

  for (rtx_insn *use : uses)
    remove_value_note (use);
  if (dump_file)
    fprintf (dump_file, "%d instructions read row %d of r%d, not r%d.\n",
	     uses.length (), row, REGNO (matrix), REGNO (reg));
  forget_debug_uses (reg);
  delete_insn (insn);
  return true;
}

/* INSN copies a register into a row.  Make the instruction that computes it
   write the row.  */

bool
rows_pass::write_row (rtx_insn *insn)
{
  rtx src = SET_SRC (PATTERN (insn));
  rtx value = XVECEXP (src, 0, 1);
  if (!REG_P (value) || HARD_REGISTER_P (value))
    return false;
  rtx_insn *def = single_def (value);
  auto_vec<rtx_insn *> uses;
  if (!def
      || !get_uses (value, uses)
      || uses.length () != 1
      || reg_mentioned_p (value, XVECEXP (src, 0, 0))
      || call_between_p (def, insn))
    return false;

  rtx x = SET_SRC (PATTERN (def));
  if (modified_between_p (x, def, insn))
    return false;
  if (MEM_P (x) || x == CONST0_RTX (V4SFmode))
    {
      if (MEM_P (x) && MEM_VOLATILE_P (x))
	return false;
      if (!validate_change (insn, &XVECEXP (src, 0, 1), copy_rtx (x), false))
	return false;
    }
  else
    {
      row_insn r;
      if (!parse_insn (def, &r) || r.dest_row >= 0)
	return false;
      r.dest = SET_DEST (PATTERN (insn));
      r.base = XVECEXP (src, 0, 0);
      r.dest_row = INTVAL (XVECEXP (src, 0, 2));
      rtx pat = build_insn (r);
      if (!pat || !validate_change (insn, &PATTERN (insn), pat, false))
	return false;
    }
  remove_value_note (insn);
  if (dump_file)
    fprintf (dump_file, "Insn %d writes a row, not r%d.\n", INSN_UID (insn),
	     REGNO (value));
  forget_debug_uses (value);
  delete_insn (def);
  return true;
}

/* If X sets a row of a matrix, return the matrix that gives the others, and set
   *ROW.  */

static rtx *
set_row_base (rtx pat, int *row)
{
  if (GET_CODE (pat) != SET
      || GET_CODE (SET_SRC (pat)) != UNSPEC
      || GET_MODE (SET_DEST (pat)) != V16SFmode)
    return NULL;
  rtx src = SET_SRC (pat);
  if (XINT (src, 1) == UNSPEC_VFPU_SETROW)
    {
      *row = INTVAL (XVECEXP (src, 0, 2));
      return &XVECEXP (src, 0, 0);
    }
  if (XINT (src, 1) == UNSPEC_VFPU_ROWS
      || XINT (src, 1) == UNSPEC_VFPU_ROWS_APART)
    {
      int n = XVECLEN (src, 0);
      *row = INTVAL (XVECEXP (src, 0, n - 2)) & 3;
      return &XVECEXP (src, 0, n - 1);
    }
  return NULL;
}

/* If INSN is the last of four instructions that set the four rows of a matrix,
   what the matrix was before doesn't matter.  */

void
rows_pass::free_chain (rtx_insn *insn)
{
  int row, seen = 0;
  rtx *base;
  for (;;)
    {
      base = set_row_base (PATTERN (insn), &row);
      if (!base || !REG_P (*base) || HARD_REGISTER_P (*base))
	return;
      seen |= 1 << row;
      if (seen == 15)
	break;
      rtx_insn *def = single_def (*base);
      auto_vec<rtx_insn *> uses;
      if (!def || !get_uses (*base, uses) || uses.length () != 1
	  || count_occurrences (PATTERN (insn), *base, 0) != 1)
	return;
      insn = def;
    }

  if (count_occurrences (PATTERN (insn), *base, 0) != 1)
    return;
  /* Nothing to gain if it is a new register already.  */
  if (rtx_insn *def = single_def (*base))
    if (GET_CODE (PATTERN (def)) == CLOBBER)
      return;
  rtx x = gen_reg_rtx (V16SFmode);
  if (validate_change (insn, base, x, false))
    emit_insn_before (gen_rtx_CLOBBER (VOIDmode, x), insn);
}

/* Return the kind of UNSPEC that INSN sets a register to, or -1.  */

static int
unspec_of (rtx_insn *insn)
{
  if (!NONDEBUG_INSN_P (insn)
      || GET_CODE (PATTERN (insn)) != SET
      || GET_CODE (SET_SRC (PATTERN (insn))) != UNSPEC)
    return -1;
  return XINT (SET_SRC (PATTERN (insn)), 1);
}

void
rows_pass::run ()
{
  basic_block bb;
  rtx_insn *insn, *next;

  df_analyze ();
  bool changed = false;
  FOR_EACH_BB_FN (bb, m_fn)
    changed |= load_quads (bb);
  if (changed)
    df_analyze ();

  /* The vectors made across others.  */
  int max = max_reg_num ();
  for (int regno = FIRST_PSEUDO_REGISTER; regno < max; regno++)
    if (regno_reg_rtx[regno]
	&& GET_MODE (regno_reg_rtx[regno]) == V4SFmode
	&& DF_REG_DEF_COUNT (regno) > 0
	&& DF_REG_USE_COUNT (regno) > 0)
      {
	gather g;
	if (find_gather (regno_reg_rtx[regno], &g))
	  m_gathers.safe_push (g);
      }
  if (!m_groups.is_empty ())
    {
      calculate_dominance_info (CDI_DOMINATORS);
      for (group &g : m_groups)
	{
	  if (!check_group (g))
	    continue;
	  g.matrix = gen_reg_rtx (V16SFmode);
	  if (!replace_columns (g))
	    g.matrix = NULL_RTX;
	}
    }
  for (gather &g : m_gathers)
    if (g.group < 0 || m_groups[g.group].matrix)
      rewrite_gather (g);
  for (group &g : m_groups)
    if (g.matrix)
      make_matrix (g);

  /* The instructions that can read and write rows.  */
  FOR_EACH_BB_FN (bb, m_fn)
    {
      FOR_BB_INSNS_SAFE (bb, insn, next)
	if (unspec_of (insn) == UNSPEC_VFPU_GETROW)
	  forward_row (insn);
      FOR_BB_INSNS_SAFE (bb, insn, next)
	if (unspec_of (insn) == UNSPEC_VFPU_SETROW)
	  write_row (insn);
      FOR_BB_INSNS_SAFE (bb, insn, next)
	if (NONDEBUG_INSN_P (insn))
	  {
	    int row;
	    if (set_row_base (PATTERN (insn), &row))
	      free_chain (insn);
	  }
    }
}

const pass_data pass_data_mips_vfpu_rows =
{
  RTL_PASS, /* type */
  "vfpu_rows", /* name */
  OPTGROUP_NONE, /* optinfo_flags */
  TV_MACH_DEP, /* tv_id */
  0, /* properties_required */
  0, /* properties_provided */
  0, /* properties_destroyed */
  0, /* todo_flags_start */
  TODO_df_finish, /* todo_flags_finish */
};

/* INSN compares for conditional moves: put the result in a pseudo.  With the
   register itself, the scheduler could move an instruction that needs it for a
   mask between them.  Without masks, the register is better: the scheduler
   doesn't mix the comparisons, which would have to be saved.  */

static void
free_compare (rtx_insn *insn)
{
  rtx set = NONDEBUG_INSN_P (insn) ? single_set (insn) : NULL_RTX;
  if (!set || !REG_P (SET_DEST (set))
      || REGNO (SET_DEST (set)) != VFPU_CC_REGNUM
      || GET_MODE (SET_DEST (set)) != CCVFmode)
    return;

  rtx cc = SET_DEST (set);
  auto_vec<rtx_insn *, 4> users;
  basic_block bb = BLOCK_FOR_INSN (insn);
  rtx_insn *last = NULL;
  for (rtx_insn *next = NEXT_INSN (insn); next != NEXT_INSN (BB_END (bb));
       next = NEXT_INSN (next))
    {
      if (!NONDEBUG_INSN_P (next))
	continue;
      if (reg_referenced_p (cc, PATTERN (next)))
	{
	  rtx move = single_set (next);
	  if (!move || GET_CODE (SET_SRC (move)) != IF_THEN_ELSE
	      || !REG_P (SET_DEST (move)))
	    return;
	  users.safe_push (next);
	}
      if (reg_set_p (cc, next))
	{
	  last = next;
	  break;
	}
    }
  if (users.is_empty ()
      || (!last && REGNO_REG_SET_P (df_get_live_out (bb), VFPU_CC_REGNUM)))
    return;

  rtx reg = gen_reg_rtx (CCVFmode);
  validate_change (insn, &SET_DEST (set), reg, true);
  for (rtx_insn *user : users)
    {
      validate_replace_rtx_group (cc, reg, user);
      if (rtx note = find_reg_note (user, REG_DEAD, cc))
	remove_note (user, note);
      remove_reg_equal_equiv_notes (user);
    }
  if (!apply_change_group ())
    gcc_unreachable ();
}

class pass_mips_vfpu_rows : public rtl_opt_pass
{
public:
  pass_mips_vfpu_rows (gcc::context *ctxt)
    : rtl_opt_pass (pass_data_mips_vfpu_rows, ctxt)
  {}

  bool gate (function *) final override
  {
    return optimize > 0 && TARGET_VFPU;
  }
  unsigned int execute (function *fn) final override
  {
    basic_block bb;
    rtx_insn *insn;
    bool mask_p = false;
    for (int i = LAST_VIRTUAL_REGISTER + 1; i < max_reg_num (); i++)
      if (regno_reg_rtx[i]
	  && GET_MODE_CLASS (GET_MODE (regno_reg_rtx[i])) == MODE_VECTOR_BOOL)
	mask_p = true;
    if (mask_p)
      {
	df_analyze ();
	FOR_EACH_BB_FN (bb, fn)
	  FOR_BB_INSNS (bb, insn)
	    free_compare (insn);
      }
    rows_pass (fn).run ();
    return 0;
  }
};

} // anon namespace

rtl_opt_pass *
make_pass_mips_vfpu_rows (gcc::context *ctxt)
{
  return new pass_mips_vfpu_rows (ctxt);
}
