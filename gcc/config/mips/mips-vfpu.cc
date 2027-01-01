/* Subroutines for the VFPU, the vector unit of the PSP's Allegrex.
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

/* The VFPU's 128 registers are 8 matrices of 4x4 single-precision numbers.
   A pair, a quad or a matrix is always allocated in columns, whose
   registers are consecutive.  See mips.h.

   A prefix (vpfxs, vpfxt, vpfxd) changes the operands of the next VFPU
   calculation only.  It is never represented in the RTL: an insn that needs
   one contains it, so that nothing can come between the two.  */

#define IN_TARGET_CODE 1

#include "config.h"
#include "system.h"
#include "coretypes.h"
#include "backend.h"
#include "target.h"
#include "rtl.h"
#include "tree.h"
#include "df.h"
#include "insn-attr.h"
#include "memmodel.h"
#include "tm_p.h"
#include "optabs.h"
#include "regs.h"
#include "emit-rtl.h"
#include "recog.h"
#include "output.h"
#include "explow.h"
#include "expr.h"
#include "except.h"
#include "function.h"
#include "real.h"
#include "vec-perm-indices.h"
#include "diagnostic-core.h"

static const char lane_name[4] = { 'x', 'y', 'z', 'w' };

/* Return true if arguments and return values of type TYPE belong to the
   VFPU.  */

bool
mips_vfpu_type_p (const_tree type)
{
  if (!TARGET_VFPU || !type || !VECTOR_TYPE_P (type)
      || VECTOR_BOOLEAN_TYPE_P (type))
    return false;

  const_tree element = TREE_TYPE (type);
  if (!SCALAR_FLOAT_TYPE_P (element) && !INTEGRAL_TYPE_P (element))
    return false;
  if (TYPE_PRECISION (element) != 32)
    return false;

  HOST_WIDE_INT size = int_size_in_bytes (type);
  return size == 8 || size == 16 || size == 64;
}

/* Return true if the current function must save M400 to M700 whether or
   not it uses them, because something can come back into it without having
   run the epilogues of the functions in between.  */

bool
mips_vfpu_save_all_p (void)
{
  if (!TARGET_VFPU)
    return false;

  if (cfun->calls_setjmp || cfun->has_nonlocal_label)
    return true;

  if (cfun->eh)
    {
      eh_region region;
      unsigned int i;

      FOR_EACH_VEC_SAFE_ELT (cfun->eh->region_array, i, region)
	if (region
	    && (region->type == ERT_TRY
		|| region->type == ERT_ALLOWED_EXCEPTIONS))
	  return true;
    }
  return false;
}

/* The constants of the source prefixes, positive and negative.  */
static const char *const prefix_names[2][8] = {
  { "0", "1", "2", "1/2", "3", "1/3", "1/4", "1/6" },
  { "-0", "-1", "-2", "-1/2", "-3", "-1/3", "-1/4", "-1/6" }
};

/* If X is a constant that a source prefix can make, return its assembler
   name, otherwise return null.  */

static const char *
mips_vfpu_prefix_constant (rtx x)
{
  static const long bits[8] = {
    0x00000000, 0x3f800000, 0x40000000, 0x3f000000,
    0x40400000, 0x3eaaaaab, 0x3e800000, 0x3e2aaaab
  };
  long value;

  if (GET_CODE (x) != CONST_DOUBLE || GET_MODE (x) != SFmode)
    return NULL;

  REAL_VALUE_TO_TARGET_SINGLE (*CONST_DOUBLE_REAL_VALUE (x), value);
  value &= 0xffffffff;
  for (unsigned int i = 0; i < 8; i++)
    {
      if (value == bits[i])
	return prefix_names[0][i];
      if (i != 0 && value == (bits[i] | 0x80000000))
	return prefix_names[1][i];
    }
  return NULL;
}

/* If X is a constant that a source prefix can make, return its number: bits 0
   to 2 choose the constant, bit 3 is its sign.  Otherwise return -1.  */

int
mips_vfpu_prefix_number (rtx x)
{
  for (int i = 0; i < 16; i++)
    if (mips_vfpu_prefix_constant (x) == prefix_names[i >> 3][i & 7])
      return i;
  return -1;
}

/* Return true if X is an SFmode constant that vfim.s can load exactly.  */

bool
mips_vfpu_half_constant_p (rtx x)
{
  long value;

  if (GET_CODE (x) != CONST_DOUBLE || GET_MODE (x) != SFmode)
    return false;

  REAL_VALUE_TO_TARGET_SINGLE (*CONST_DOUBLE_REAL_VALUE (x), value);
  value &= 0x7fffffff;
  return (value == 0
	  || ((value & 0x1fff) == 0 && IN_RANGE (value >> 23, 113, 142)));
}

/* Return true if X is the 4x4 identity matrix.  */

static bool
mips_vfpu_identity_p (rtx x)
{
  if (GET_MODE (x) != V16SFmode)
    return false;
  for (int i = 0; i < 16; i++)
    if (CONST_VECTOR_ELT (x, i)
	!= (i % 5 == 0 ? CONST1_RTX (SFmode) : CONST0_RTX (SFmode)))
      return false;
  return true;
}

/* Return the number of instructions needed to load vector constant X into
   a VFPU register without using memory, or 0 if it can't be done.  */

int
mips_vfpu_const_insns (rtx x)
{
  machine_mode mode = GET_MODE (x);

  if (GET_CODE (x) != CONST_VECTOR || !VFPU_MODE_P (mode))
    return 0;

  if (x == CONST0_RTX (mode) || mips_vfpu_identity_p (x))
    return 1;

  if (mode != V2SFmode && mode != V4SFmode)
    return 0;

  if (x == CONST1_RTX (mode))
    return 1;
  for (int i = 0; i < CONST_VECTOR_NUNITS (x); i++)
    if (!mips_vfpu_prefix_constant (CONST_VECTOR_ELT (x, i)))
      return 0;
  return 2;
}

/* Return the value that mask constant X has in VFPU_CC.  */

static int
mips_vfpu_mask_value (rtx x)
{
  int value = 0;

  for (int i = 0; i < CONST_VECTOR_NUNITS (x); i++)
    if (CONST_VECTOR_ELT (x, i) != const0_rtx)
      value |= 1 << i;
  return value;
}

/* Print VFPU register OP.  LETTER is:

   'e'	the transposed form of a matrix
   'Q'	the whole column that contains OP
   'r'  the first row of a matrix, without the number of the row.  */

void
mips_vfpu_print_reg (FILE *file, rtx op, int letter)
{
  unsigned int reg = REGNO (op) - VFPU_REG_FIRST;
  unsigned int matrix = reg >> 4, column = (reg >> 2) & 3, row = reg & 3;

  if (letter == 'Q')
    fprintf (file, "C%d%d0", matrix, column);
  else if (letter == 'e')
    fprintf (file, "E%d00", matrix);
  else if (letter == 'r')
    fprintf (file, "R%d0", matrix);
  else if (letter != 0 && letter != 'z')
    output_operand_lossage ("invalid use of '%%%c'", letter);
  else
    switch (GET_MODE_SIZE (GET_MODE (op)))
      {
      case 8:
      case 16:
	fprintf (file, "C%d%d%d", matrix, column, row);
	break;
      case 64:
	fprintf (file, "M%d00", matrix);
	break;
      default:
	fprintf (file, "S%d%d%d", matrix, column, row);
	break;
      }
}

/* Return the letter that gives the size of a move of mode MODE.  */

static char
mips_vfpu_size_letter (machine_mode mode)
{
  switch (GET_MODE_SIZE (mode))
    {
    case 4: return 's';
    case 8: return 'p';
    default: return 'q';
    }
}

/* Return true if the move from SRC to DEST involves the VFPU and must be
   split into smaller ones after reload.  */

bool
mips_vfpu_split_move_p (rtx dest, rtx src)
{
  unsigned int size = GET_MODE_SIZE (GET_MODE (dest));

  if (size == 4 || size == 16)
    return false;
  if (VFPU_REG_RTX_P (dest))
    return !(VFPU_REG_RTX_P (src) || CONSTANT_P (src));
  return true;
}

/* Split a move of a pair or a matrix.  */

void
mips_vfpu_split_move (rtx dest, rtx src)
{
  machine_mode mode = GET_MODE (dest);
  machine_mode piece = (GET_MODE_SIZE (mode) == 64
			? (FLOAT_MODE_P (mode) ? V4SFmode : V4SImode)
			: GET_MODE_INNER (mode));
  int step = GET_MODE_SIZE (piece);
  int n = GET_MODE_SIZE (mode) / step;
  rtx d[4], s[4];

  for (int i = 0; i < n; i++)
    {
      d[i] = simplify_gen_subreg (piece, dest, mode, i * step);
      s[i] = simplify_gen_subreg (piece, src, mode, i * step);
      gcc_assert (d[i] && s[i]);
    }

  /* Only a pair of GPRs can overlap the source or its address.  */
  bool backwards = n == 2 && reg_overlap_mentioned_p (d[0], s[1]);
  for (int i = 0; i < n; i++)
    {
      int j = backwards ? n - 1 - i : i;
      mips_emit_move (d[j], s[j]);
    }
}

/* Return the assembler template for a move from SRC to DEST, one of which
   at least is a VFPU register, or null if the VFPU isn't involved.  */

const char *
mips_vfpu_output_move (rtx dest, rtx src)
{
  static char buffer[80];
  machine_mode mode = GET_MODE (dest);
  char size = mips_vfpu_size_letter (mode);

  if (!VFPU_REG_RTX_P (dest) && !VFPU_REG_RTX_P (src))
    {
      if (GET_CODE (src) != CONST_DOUBLE || src == CONST0_RTX (mode)
	  || !REG_P (dest) || !GP_REG_P (REGNO (dest)))
	return NULL;

      long value;
      REAL_VALUE_TO_TARGET_SINGLE (*CONST_DOUBLE_REAL_VALUE (src), value);
      snprintf (buffer, sizeof buffer, "li\t%%0,0x%lx", value & 0xffffffff);
      return buffer;
    }
  if (mips_vfpu_split_move_p (dest, src))
    return "#";

  bool matrix_p = GET_MODE_SIZE (mode) == 64;
  if (!VFPU_REG_RTX_P (dest))
    {
      if (REG_P (dest))
	return "mfv\t%0,%1";
      snprintf (buffer, sizeof buffer, "sv.%c\t%%1,%%0", size);
      return buffer;
    }

  if (REG_P (src))
    {
      if (GP_REG_P (REGNO (src)))
	return "mtv\t%1,%0";
      snprintf (buffer, sizeof buffer, "%s.%c\t%%0,%%1",
		matrix_p ? "vmmov" : "vmov", size);
      return buffer;
    }

  if (MEM_P (src))
    {
      snprintf (buffer, sizeof buffer, "lv.%c\t%%0,%%1", size);
      return buffer;
    }

  if (src == CONST0_RTX (mode))
    {
      snprintf (buffer, sizeof buffer, "%s.%c\t%%0",
		matrix_p ? "vmzero" : "vzero", size);
      return buffer;
    }

  if (GET_CODE (src) == CONST_DOUBLE)
    {
      char value[40];
      real_to_decimal (value, CONST_DOUBLE_REAL_VALUE (src), sizeof value,
		       0, 1);
      snprintf (buffer, sizeof buffer, "vfim.s\t%%0,%s", value);
      return buffer;
    }

  gcc_assert (GET_CODE (src) == CONST_VECTOR);
  if (matrix_p)
    {
      gcc_assert (mips_vfpu_identity_p (src));
      return "vmidt.q\t%0";
    }
  if (src == CONST1_RTX (mode))
    {
      snprintf (buffer, sizeof buffer, "vone.%c\t%%0", size);
      return buffer;
    }

  int length = snprintf (buffer, sizeof buffer, "vmov.%c\t%%0,%%0", size);
  for (int i = 0; i < CONST_VECTOR_NUNITS (src); i++)
    length += snprintf (buffer + length, sizeof buffer - length, "%c%s",
			i ? ',' : '[',
			mips_vfpu_prefix_constant (CONST_VECTOR_ELT (src,
								     i)));
  snprintf (buffer + length, sizeof buffer - length, "]");
  return buffer;
}

/* Return the assembler template for a move of a mask.  */

const char *
mips_vfpu_output_mask_move (rtx dest, rtx src)
{
  static char buffer[60];
  int all = (1 << GET_MODE_NUNITS (GET_MODE (dest))) - 1;

  if (MEM_P (dest))
    return "sb\t%z1,%0";
  if (GP_REG_P (REGNO (dest)))
    {
      if (MEM_P (src))
	return "lbu\t%0,%1";
      if (CONSTANT_P (src))
	{
	  snprintf (buffer, sizeof buffer, "li\t%%0,%d",
		    mips_vfpu_mask_value (src));
	  return buffer;
	}
      if (GP_REG_P (REGNO (src)))
	return "move\t%0,%1";
      /* The other bits of VFPU_CC aren't part of the mask.  */
      snprintf (buffer, sizeof buffer,
		"mfvc\t%%0,$131\n\tandi\t%%0,%%0,%d", all);
      return buffer;
    }
  gcc_assert (REGNO (dest) == VFPU_CC_REGNUM);
  return "mtvc\t%z1,$131";
}

/* Output template TEMPL, which has N operands, once for each part of mode
   PART of the operands.  Operands of mode PART are used as they are.  */

const char *
mips_vfpu_output_parts (const char *templ, rtx *operands, int n,
			machine_mode part)
{
  int step = GET_MODE_SIZE (part) / UNITS_PER_WORD;
  int count = (GET_MODE_SIZE (GET_MODE (operands[0]))
	       / GET_MODE_SIZE (part));
  rtx ops[4];

  for (int i = 0; i < count; i++)
    {
      for (int j = 0; j < n; j++)
	ops[j] = (GET_MODE_SIZE (GET_MODE (operands[j]))
		  <= GET_MODE_SIZE (part)
		  ? operands[j]
		  : gen_rtx_REG (part, REGNO (operands[j]) + i * step));
      output_asm_insn (templ, ops);
    }
  return "";
}

/* Return the template that copies SFmode or SImode operand 1 into every
   lane of operand 0.  */

const char *
mips_vfpu_output_dup (rtx *operands)
{
  static char buffer[60];
  char lane = lane_name[(REGNO (operands[1]) - VFPU_REG_FIRST) & 3];

  /* The swizzle of a pair only reaches its own two lanes.  */
  if (GET_MODE_SIZE (GET_MODE (operands[0])) == 8)
    {
      operands[1] = gen_rtx_REG (V2SFmode, REGNO (operands[1]) & ~1);
      lane = lane_name[lane == 'y' || lane == 'w'];
      snprintf (buffer, sizeof buffer, "vmov.p\t%%0,%%1[%c,%c]", lane, lane);
    }
  else
    snprintf (buffer, sizeof buffer, "vmov.q\t%%0,%%Q1[%c,%c,%c,%c]",
	      lane, lane, lane, lane);
  return buffer;
}

/* Return the template of a permutation: PARALLEL gives the lanes of
   operand 0, in operand 1 followed by operand 2 (unless ONE_P).  */

const char *
mips_vfpu_output_perm (rtx parallel, bool one_p)
{
  static char buffer[160];
  int n = XVECLEN (parallel, 0), length = 0;
  char size = n == 2 ? 'p' : 'q';

  for (int source = 0; source < (one_p ? 1 : 2); source++)
    {
      length += snprintf (buffer + length, sizeof buffer - length,
			  "%svmov.%c\t%%0", source ? "\n\t" : "", size);
      if (source == 1)
	for (int i = 0; i < n; i++)
	  length += snprintf (buffer + length, sizeof buffer - length, "%c%s",
			      i ? ',' : '[',
			      INTVAL (XVECEXP (parallel, 0, i)) < n
			      ? "m" : "");
      length += snprintf (buffer + length, sizeof buffer - length, "%s,%%%d",
			  source ? "]" : "", source + 1);
      for (int i = 0; i < n; i++)
	{
	  int lane = INTVAL (XVECEXP (parallel, 0, i));
	  length += snprintf (buffer + length, sizeof buffer - length, "%c%c",
			      i ? ',' : '[',
			      lane / n == source ? lane_name[lane % n]
			      : lane_name[i]);
	}
      length += snprintf (buffer + length, sizeof buffer - length, "]");
    }
  return buffer;
}

/* Return the template of a copy of a quad with the prefix that CODE describes:
   for each lane, from bit 6 * I, the number of a lane and its sign (8) and
   absolute value (16), or 32 and the number of a constant.  */

const char *
mips_vfpu_output_swizzle (int code)
{
  static char buffer[80];
  int length = snprintf (buffer, sizeof buffer, "vmov.q\t%%0,%%1");

  for (int i = 0; i < 4; i++)
    {
      int one = (code >> (6 * i)) & 63;
      char mark = i ? ',' : '[';
      if (one & 32)
	length += snprintf (buffer + length, sizeof buffer - length, "%c%s",
			    mark, prefix_names[(one >> 3) & 1][one & 7]);
      else
	length += snprintf (buffer + length, sizeof buffer - length,
			    one & 16 ? "%c%s|%c|" : "%c%s%c", mark,
			    one & 8 ? "-" : "", lane_name[one & 3]);
    }
  snprintf (buffer + length, sizeof buffer - length, "]");
  return buffer;
}

/* Return the template of a vrot whose lanes are described by KIND.  N is the
   number of lanes.  */

const char *
mips_vfpu_output_rot (int n, int kind)
{
  static char buffer[60];
  int sine = (kind >> 2) & 3, cosine = kind & 3, length;

  length = snprintf (buffer, sizeof buffer, "vrot.%c\t%%0,%%1,",
		     "  ptq"[n]);
  for (int i = 0; i < n; i++)
    length += snprintf (buffer + length, sizeof buffer - length, "%c%s",
			i ? ',' : '[',
			i == cosine ? "c"
			: i == sine || sine == cosine
			? (kind & 16 ? "-s" : "s") : "0");
  snprintf (buffer + length, sizeof buffer - length, "]");
  return buffer;
}

/* The conditions of vcmp.  */
enum { VCMP_EQ = 1, VCMP_LT, VCMP_LE, VCMP_NE = 5, VCMP_GE, VCMP_GT,
       VCMP_EZ, VCMP_EN, VCMP_NZ = 12 };

/* Return the template of a vcmp of size SIZE and condition COND.  */

const char *
mips_vfpu_output_cmp (char size, int cond)
{
  static const char *const names[16] = {
    "FL", "EQ", "LT", "LE", "TR", "NE", "GE", "GT",
    "EZ", "EN", "EI", "ES", "NZ", "NN", "NI", "NS"
  };
  static char buffer[40];

  snprintf (buffer, sizeof buffer, "vcmp.%c\t%s,%%1,%%2", size, names[cond]);
  return buffer;
}

/* Return the vcmp condition for CODE, or for its reverse, in which case
   set *INVERT_P.  Return 0 if one vcmp isn't enough.  */

static int
mips_vfpu_condition (enum rtx_code code, bool *invert_p)
{
  *invert_p = false;
  switch (code)
    {
    case EQ: return VCMP_EQ;
    case NE: return VCMP_NE;
    case LT: return VCMP_LT;
    case LE: return VCMP_LE;
    case GT: return VCMP_GT;
    case GE: return VCMP_GE;
    default: break;
    }
  *invert_p = true;
  switch (code)
    {
    case UNLT: return VCMP_GE;
    case UNLE: return VCMP_GT;
    case UNGT: return VCMP_LE;
    case UNGE: return VCMP_LT;
    default: return 0;
    }
}

/* Emit MASK = A COND B.  */

static void
mips_vfpu_emit_vcmp (rtx mask, rtx a, rtx b, int cond)
{
  rtx x = gen_rtx_UNSPEC (GET_MODE (mask),
			  gen_rtvec (3, a, b, GEN_INT (cond)), UNSPEC_VFPU_CMP);
  emit_insn (gen_rtx_SET (mask, x));
}

/* Set mask TARGET to the comparison CODE of vectors A and B.  */

void
mips_vfpu_expand_vec_cmp (rtx target, enum rtx_code code, rtx a, rtx b)
{
  machine_mode mode = GET_MODE (target);
  bool invert_p;
  int cond = mips_vfpu_condition (code, &invert_p);
  rtx mask = invert_p ? gen_reg_rtx (mode) : target;

  if (cond)
    mips_vfpu_emit_vcmp (mask, a, b, cond);
  else
    {
      rtx x = gen_reg_rtx (mode), y = gen_reg_rtx (mode);
      invert_p = code == ORDERED || code == UNEQ;
      if (!invert_p)
	mask = target;
      if (code == ORDERED || code == UNORDERED)
	{
	  mips_vfpu_emit_vcmp (x, a, a, VCMP_EN);
	  mips_vfpu_emit_vcmp (y, b, b, VCMP_EN);
	}
      else
	{
	  gcc_assert (code == UNEQ || code == LTGT);
	  mips_vfpu_emit_vcmp (x, a, b, VCMP_LT);
	  mips_vfpu_emit_vcmp (y, a, b, VCMP_GT);
	}
      emit_insn (gen_rtx_SET (mask, gen_rtx_IOR (mode, x, y)));
    }
  if (invert_p)
    emit_insn (gen_rtx_SET (target, gen_rtx_NOT (mode, mask)));
}

/* Try to emit a branch to LABEL if SFmode A CODE B, compared by the VFPU.
   Return false if one comparison isn't enough.  */

bool
mips_vfpu_expand_branch (enum rtx_code code, rtx a, rtx b, rtx label)
{
  bool invert_p;
  int cond = mips_vfpu_condition (code, &invert_p);

  if (!cond)
    return false;

  rtx cc = gen_rtx_REG (CCVFmode, VFPU_CC_REGNUM);
  mips_vfpu_emit_vcmp (cc, a, b, cond);
  rtx test = gen_rtx_fmt_ee (invert_p ? EQ : NE, VOIDmode, cc, const0_rtx);
  emit_jump_insn (gen_condjump (test, label));
  return true;
}

/* Emit the comparison CODE of SFmode A and B, and return the register that says
   whether it is true, or false if *INVERT_P.  A_ZERO_P and B_ZERO_P say
   whether A and B are zero.  Return null if one vcmp isn't enough.  */

rtx
mips_vfpu_emit_compare (enum rtx_code code, rtx a, rtx b, bool a_zero_p,
			bool b_zero_p, bool *invert_p)
{
  int cond = mips_vfpu_condition (code, invert_p);

  if (!cond)
    return NULL_RTX;
  if ((a_zero_p || b_zero_p) && (code == EQ || code == NE))
    {
      cond = code == EQ ? VCMP_EZ : VCMP_NZ;
      a = b = b_zero_p ? a : b;
    }
  rtx cc = gen_rtx_REG (CCVFmode, VFPU_CC_REGNUM);
  mips_vfpu_emit_vcmp (cc, a, b, cond);
  return cc;
}

/* Expand the conditional move with OPERANDS: the destination, the comparison,
   the value if it is true and the other value.  Return false if the VFPU isn't
   to make the comparison.  */

bool
mips_vfpu_expand_cmov (rtx *operands)
{
  enum rtx_code code = GET_CODE (operands[1]);
  rtx a = XEXP (operands[1], 0), b = XEXP (operands[1], 1);
  machine_mode mode = GET_MODE (operands[0]);

  if (GET_MODE (a) == CCVFmode)
    {
      if ((code != EQ && code != NE) || b != const0_rtx)
	return false;
    }
  else
    {
      bool invert_p;
      if (!TARGET_VFPU_SCALAR
	  || (GET_MODE (a) != SFmode && GET_MODE (b) != SFmode)
	  || !mips_vfpu_condition (code, &invert_p))
	return false;
      a = mips_vfpu_emit_compare (code, force_reg (SFmode, a),
				  force_reg (SFmode, b),
				  a == CONST0_RTX (SFmode),
				  b == CONST0_RTX (SFmode), &invert_p);
      code = invert_p ? EQ : NE;
    }
  rtx test = gen_rtx_fmt_ee (code, VOIDmode, a, const0_rtx);
  rtx x = gen_rtx_IF_THEN_ELSE (mode, test, force_reg (mode, operands[2]),
				force_reg (mode, operands[3]));
  emit_insn (gen_rtx_SET (operands[0], x));
  return true;
}

/* Initialize vector TARGET from the elements in VALS.  */

void
mips_vfpu_expand_vector_init (rtx target, rtx vals)
{
  machine_mode mode = GET_MODE (target);
  machine_mode inner = GET_MODE_INNER (mode);
  int n = XVECLEN (vals, 0), constants = 0;
  bool same_p = true;
  rtx first = XVECEXP (vals, 0, 0);

  for (int i = 0; i < n; i++)
    {
      rtx x = XVECEXP (vals, 0, i);
      if (CONST_INT_P (x) || CONST_DOUBLE_P (x))
	constants++;
      if (i > 0 && !rtx_equal_p (x, first))
	same_p = false;
    }

  if (constants == n)
    {
      emit_move_insn (target, gen_rtx_CONST_VECTOR (mode, XVEC (vals, 0)));
      return;
    }

  if (same_p && n <= 4)
    {
      rtx x = gen_rtx_VEC_DUPLICATE (mode, force_reg (inner, first));
      emit_insn (gen_rtx_SET (target, x));
      return;
    }

  /* mips-vfpu-lanes.cc finds how.  */
  if (mode == V4SFmode && optimize && currently_expanding_to_rtl)
    {
      rtx x[4];
      for (int i = 0; i < 4; i++)
	x[i] = force_reg (SFmode, XVECEXP (vals, 0, i));
      emit_insn (gen_vfpu_vector (target, x[0], x[1], x[2], x[3]));
      return;
    }

  rtx temp = gen_reg_rtx (mode);
  if (constants)
    {
      rtvec v = rtvec_alloc (n);
      for (int i = 0; i < n; i++)
	{
	  rtx x = XVECEXP (vals, 0, i);
	  RTVEC_ELT (v, i) = (CONST_INT_P (x) || CONST_DOUBLE_P (x)
			      ? x : CONST0_RTX (inner));
	}
      emit_move_insn (temp, gen_rtx_CONST_VECTOR (mode, v));
    }
  else
    emit_clobber (temp);

  for (int i = 0; i < n; i++)
    {
      rtx x = XVECEXP (vals, 0, i);
      if (!CONST_INT_P (x) && !CONST_DOUBLE_P (x))
	emit_move_insn (simplify_gen_subreg (inner, temp, mode, 4 * i),
			force_reg (inner, x));
    }
  emit_move_insn (target, temp);
}

/* Return true if PARALLEL selects the transposed form of a matrix.  */

bool
mips_vfpu_transpose_parallel_p (rtx parallel)
{
  if (XVECLEN (parallel, 0) != 16)
    return false;
  for (int i = 0; i < 16; i++)
    if (INTVAL (XVECEXP (parallel, 0, i)) != (i & 3) * 4 + (i >> 2))
      return false;
  return true;
}

/* Implement TARGET_VECTORIZE_VEC_PERM_CONST for the VFPU's modes.  */

bool
mips_vfpu_vec_perm_const (machine_mode mode, rtx target, rtx op0, rtx op1,
			  const vec_perm_indices &sel)
{
  int n = GET_MODE_NUNITS (mode), which = 0;
  int lanes[16];

  for (int i = 0; i < n; i++)
    {
      lanes[i] = sel[i].to_constant () & (2 * n - 1);
      which |= lanes[i] < n ? 1 : 2;
    }

  if (which == 3 && target && rtx_equal_p (op0, op1))
    which = 1;
  if (which != 3)
    for (int i = 0; i < n; i++)
      lanes[i] &= n - 1;

  if (n == 16)
    {
      if (which == 3)
	return false;
      for (int i = 0; i < 16; i++)
	if (lanes[i] != (i & 3) * 4 + (i >> 2))
	  return false;
    }

  if (!target)
    return true;

  rtvec v = rtvec_alloc (n);
  for (int i = 0; i < n; i++)
    RTVEC_ELT (v, i) = GEN_INT (lanes[i]);
  rtx parallel = gen_rtx_PARALLEL (VOIDmode, v), x;
  if (which == 3)
    x = gen_rtx_VEC_CONCAT (mode_for_vector (GET_MODE_INNER (mode),
					    2 * n).require (),
			    force_reg (mode, op0), force_reg (mode, op1));
  else
    {
      x = force_reg (mode, which == 2 ? op1 : op0);
      bool identity_p = true;
      for (int i = 0; i < n; i++)
	identity_p &= lanes[i] == i;
      if (identity_p)
	{
	  emit_move_insn (target, x);
	  return true;
	}
    }
  emit_insn (gen_rtx_SET (target, gen_rtx_VEC_SELECT (mode, x, parallel)));
  return true;
}

/* Move a vector whose alignment isn't that of its mode, word by word.  */

void
mips_vfpu_expand_misaligned_move (rtx dest, rtx src)
{
  machine_mode mode = GET_MODE (dest), inner = GET_MODE_INNER (mode);
  int n = GET_MODE_NUNITS (mode);

  if (!MEM_P (dest) && !MEM_P (src))
    {
      emit_move_insn (dest, src);
      return;
    }
  if (MEM_P (dest))
    src = force_reg (mode, src);

  rtx value = MEM_P (dest) ? src : gen_reg_rtx (mode);
  rtx mem = MEM_P (dest) ? dest : src;
  if (!MEM_P (dest))
    emit_clobber (value);

  for (int i = 0; i < n; i++)
    {
      rtx lane = simplify_gen_subreg (inner, value, mode, 4 * i);
      if (MEM_ALIGN (mem) >= 32)
	{
	  rtx word = adjust_address (mem, inner, 4 * i);
	  if (MEM_P (dest))
	    emit_move_insn (word, lane);
	  else
	    emit_move_insn (lane, word);
	}
      else if (MEM_P (dest))
	{
	  rtx word = gen_reg_rtx (inner);
	  emit_move_insn (word, lane);
	  word = gen_lowpart (SImode, word);
	  bool ok = mips_expand_ins_as_unaligned_store
	    (adjust_bitfield_address_size (mem, BLKmode, 4 * i, 4), word,
	     32, 0);
	  gcc_assert (ok);
	}
      else
	{
	  rtx word = gen_reg_rtx (SImode);
	  bool ok = mips_expand_ext_as_unaligned_load
	    (word, adjust_bitfield_address_size (mem, BLKmode, 4 * i, 4), 32,
	     0, false);
	  gcc_assert (ok);
	  emit_move_insn (lane, gen_lowpart (inner, word));
	}
    }
  if (!MEM_P (dest))
    emit_move_insn (dest, value);
}

/* Move SCALAR into lane LANE of VECTOR if SET_P, otherwise move the lane
   into SCALAR.  */

void
mips_vfpu_expand_lane (rtx vector, rtx scalar, int lane, bool set_p)
{
  machine_mode mode = GET_MODE (vector);
  rtx x = simplify_gen_subreg (GET_MODE_INNER (mode), vector, mode, 4 * lane);

  if (set_p)
    emit_move_insn (x, scalar);
  else
    emit_move_insn (scalar, x);
}

/* The functions of mips-vfpu.def.  */
static const struct {
  const char *name;
  enum vfpu_op_kind kind;
  int low, high;
} vfpu_ops[] = {
#define VFPU_OP(NAME, FUNCTION_TYPE, KIND, LOW, HIGH)			\
  { #NAME, VFPU_OP_##KIND, LOW, HIGH },
#include "mips-vfpu.def"
#undef VFPU_OP
};

/* Return the letter that gives the size of function OP.  */

char
mips_vfpu_op_size (int op)
{
  return vfpu_ops[op].name[strlen (vfpu_ops[op].name) - 1];
}

/* Return how long instruction NAME takes, as a value of attribute vfpu_time.
   The last letter of NAME is the size.  */

int
mips_vfpu_name_time (const char *name)
{
  static const char *const functions[] = {
    "vrcp", "vnrcp", "vrsq", "vsqrt", "vsin", "vnsin", "vcos", "vasin",
    "vexp2", "vrexp2", "vlog2"
  };
  static const char *const moves[] = {
    "vmov", "vabs", "vneg", "vidt", "vzero", "vone", "vcst",
    "vsat0", "vsat1", "vi2uc", "vi2c", "vi2us", "vi2s", "vus2i", "vs2i",
    "vuc2i", "vc2i", "vt4444", "vt5551", "vt5650"
  };
  static const char *const sums[] = { "vdot", "vhdp", "vfad", "vavg", "vdet" };
  size_t length = strlen (name) - 2;
  char size = name[length + 1];
  auto one_of = [&] (const char *const *names, size_t count)
    {
      for (size_t i = 0; i < count; i++)
	if (strlen (names[i]) == length && !strncmp (names[i], name, length))
	  return true;
      return false;
    };

  if (one_of (functions, ARRAY_SIZE (functions)))
    return (size == 's' ? VFPU_TIME_DOT : size == 'p' ? VFPU_TIME_LONG2
	    : size == 't' ? VFPU_TIME_LONG3 : VFPU_TIME_LONG4);
  if (one_of (moves, ARRAY_SIZE (moves)))
    return VFPU_TIME_MOVE;
  if (one_of (sums, ARRAY_SIZE (sums)))
    return VFPU_TIME_DOT;
  if (startswith (name, "vdiv_"))
    return (size == 's' ? VFPU_TIME_DIV1 : size == 'p' ? VFPU_TIME_DIV2
	    : size == 't' ? VFPU_TIME_DIV3 : VFPU_TIME_DIV4);
  if (startswith (name, "vrot_"))
    return VFPU_TIME_LONG2;
  if (startswith (name, "vtfm") || startswith (name, "vhtfm")
      || startswith (name, "vqmul_"))
    return (size == 'p' ? VFPU_TIME_LONG2 : size == 't' ? VFPU_TIME_LONG3
	    : VFPU_TIME_LONG4);
  if (startswith (name, "vmscl_"))
    return (size == 'p' ? VFPU_TIME_SCALE2 : size == 't' ? VFPU_TIME_SCALE3
	    : VFPU_TIME_SCALE4);
  if (startswith (name, "vrndi_") || startswith (name, "vrndf"))
    return (size == 's' ? VFPU_TIME_RANDOM1 : size == 'p' ? VFPU_TIME_RANDOM2
	    : size == 't' ? VFPU_TIME_RANDOM3 : VFPU_TIME_RANDOM4);
  if (startswith (name, "vcrsp_"))
    return VFPU_TIME_LONG3;
  if (startswith (name, "vmmul_"))
    return (size == 'p' || size == 's' ? VFPU_TIME_LONG4
	    : size == 't' ? VFPU_TIME_LONG9 : VFPU_TIME_LONG16);
  if (startswith (name, "vmmov_") || startswith (name, "vmidt_")
      || startswith (name, "vmzero_") || startswith (name, "vmone_"))
    return (size == 'p' ? VFPU_TIME_COPY2 : size == 't' ? VFPU_TIME_COPY3
	    : VFPU_TIME_COPY4);
  return VFPU_TIME_ARITH;
}

/* The same for the instruction of function OP.  */

int
mips_vfpu_op_time (int op)
{
  return mips_vfpu_name_time (vfpu_ops[op].name);
}

/* Return the template of the instruction of function OP, which has INPUTS
   registers to read and maybe the constant IMM.  */

const char *
mips_vfpu_output_op (int op, int imm, int inputs)
{
  static const char *const constants[] = {
    "HUGE", "SQRT2", "SQRT1_2", "2_SQRTPI", "2_PI", "1_PI", "PI_4", "PI_2",
    "PI", "E", "LOG2E", "LOG10E", "LN2", "LN10", "2PI", "PI_6", "LOG10TWO",
    "LOG2TEN", "SQRT3_2"
  };
  static char buffer[80];
  const char *name = vfpu_ops[op].name;

  if (op == VFPU_OP_vrot_t)
    return mips_vfpu_output_rot (3, imm);

  int length = snprintf (buffer, sizeof buffer, "%.*s.%c\t%%0",
			 (int) strlen (name) - 2, name,
			 mips_vfpu_op_size (op));
  for (int i = 1; i <= inputs; i++)
    length += snprintf (buffer + length, sizeof buffer - length, ",%%%d", i);
  if (vfpu_ops[op].low > vfpu_ops[op].high)
    ;
  else if (inputs == 0)
    snprintf (buffer + length, sizeof buffer - length, ",VFPU_%s",
	      constants[imm - 1]);
  else
    snprintf (buffer + length, sizeof buffer - length, ",%d", imm);
  return buffer;
}

/* Return true if the VFPU repeats the instruction of function OP for each
   lane, so that it can write a lane before it reads the next one.  */

bool
mips_vfpu_op_repeated_p (int op)
{
  return ((op >= VFPU_OP_vrcp_t && op <= VFPU_OP_vrexp2_t)
	  || op == VFPU_OP_vrot_t);
}

/* Output an instruction of mips-vfpu-rows.cc: see "Instructions that read or
   write rows of matrices" in mips-vfpu.md for OPERANDS.  The instruction has
   NREGS registers to read, and writes a row if SETROW_P.  */

const char *
mips_vfpu_output_rows (rtx *operands, int nregs, bool setrow_p,
		       rtx_insn *insn)
{
  int icode = INTVAL (operands[nregs + 3]);
  int rows = INTVAL (operands[nregs + 4]);
  const struct insn_data_d *data = &insn_data[icode];
  rtx ops[MAX_RECOG_OPERANDS];

  gcc_assert (data->n_operands <= nregs + 3);
  for (int i = 0; i < data->n_operands; i++)
    {
      ops[i] = operands[i];
      if (i == 0
	  ? setrow_p
	  : (i <= nregs
	     && GET_MODE (ops[i]) == V16SFmode
	     && data->operand[i].mode == V4SFmode))
	ops[i] = gen_rtx_UNSPEC (V4SFmode,
				 gen_rtvec (2, ops[i],
					    GEN_INT ((rows >> (2 * i)) & 3)),
				 UNSPEC_VFPU_GETROW);
    }
  const char *templ;
  if (data->output_format == INSN_OUTPUT_FORMAT_FUNCTION)
    templ = data->output.function (ops, insn);
  else
    {
      gcc_assert (data->output_format == INSN_OUTPUT_FORMAT_SINGLE);
      templ = data->output.single;
    }
  output_asm_insn (templ, ops);
  return "";
}

/* How many instructions the previous function outputs, when the first
   constant is X: a permutation needs a prefix.  */

int
mips_vfpu_rows_count (rtx x)
{
  return (GET_CODE (x) == PARALLEL
	  || (CONST_INT_P (x) && (INTVAL (x) & (1 << 24)))) ? 2 : 1;
}

/* Return matrix M, of 4x4 numbers or of 2x2 for V4SFmode, transposed.  */

static rtx
mips_vfpu_transposed (rtx m)
{
  int n = GET_MODE (m) == V4SFmode ? 2 : 4;
  rtvec lanes = rtvec_alloc (n * n);

  for (int i = 0; i < n * n; i++)
    RTVEC_ELT (lanes, i) = GEN_INT (i % n * n + i / n);
  return gen_rtx_VEC_SELECT (GET_MODE (m), m,
			     gen_rtx_PARALLEL (VOIDmode, lanes));
}

/* Return a new register that contains the matrix of 2x2 numbers M,
   transposed.  */

static rtx
mips_vfpu_transpose2 (rtx m)
{
  rtx x = gen_reg_rtx (V4SFmode);
  emit_insn (gen_rtx_SET (x, mips_vfpu_transposed (m)));
  return x;
}

/* Return part I of mode MODE of register X.  */

static rtx
mips_vfpu_part (machine_mode mode, rtx x, int i)
{
  return simplify_gen_subreg (mode, x, GET_MODE (x),
			      i * GET_MODE_SIZE (mode));
}

/* Set DEST to the product of the matrix of 2x2 numbers A and of matrix or
   vector B, or of vector (B, 1) if B is a number.  FLAGS & 1 transposes A,
   FLAGS & 2 transposes B.

   No register holds such a matrix as its instructions want it, in two
   columns: here it is a quad, whose halves are the columns.  So this
   multiplies pairs, whose sums are those of the instructions.  */

static void
mips_vfpu_expand_product2 (rtx dest, rtx a, rtx b, int flags)
{
  bool homogeneous_p = GET_MODE (b) == SFmode;

  if (!(flags & 1))
    a = mips_vfpu_transpose2 (a);
  if (flags & 2)
    b = mips_vfpu_transpose2 (b);
  if (homogeneous_p)
    {
      rtx x = gen_reg_rtx (V2SFmode);
      emit_clobber (x);
      emit_move_insn (mips_vfpu_part (SFmode, x, 0), b);
      b = x;
    }

  emit_clobber (dest);
  for (int i = 0; i < (int) GET_MODE_NUNITS (GET_MODE (dest)); i++)
    {
      rtx row = force_reg (V2SFmode, mips_vfpu_part (V2SFmode, a, i & 1));
      rtx column = GET_MODE (b) == V2SFmode ? b
		   : force_reg (V2SFmode, mips_vfpu_part (V2SFmode, b, i / 2));
      rtx sum = gen_reg_rtx (SFmode);
      if (homogeneous_p)
	emit_insn (gen_rtx_SET
		   (sum, gen_rtx_UNSPEC (SFmode,
					 gen_rtvec (4, column, row,
						    GEN_INT (VFPU_OP_vhdp_p),
						    const0_rtx),
					 UNSPEC_VFPU_LANES)));
      else
	emit_insn (gen_vfpu_vdot_p (sum, row, column));
      emit_move_insn (mips_vfpu_part (SFmode, dest, i), sum);
    }
}

/* Expand EXP, a call of function OP of mips-vfpu.def.  Return its value.  */

rtx
mips_vfpu_expand_builtin (unsigned int op, tree exp)
{
  machine_mode mode = TYPE_MODE (TREE_TYPE (exp));
  rtx target = mode == VOIDmode ? const0_rtx : gen_reg_rtx (mode);
  rtx args[3];
  int nargs = 0, imm = 0, low = vfpu_ops[op].low, high = vfpu_ops[op].high;
  enum vfpu_op_kind kind = vfpu_ops[op].kind;
  int constant = (low > high ? -1
		  : kind == VFPU_OP_CMP ? 0 : call_expr_nargs (exp) - 1);

  for (int i = 0; i < call_expr_nargs (exp); i++)
    {
      tree arg = CALL_EXPR_ARG (exp, i);
      rtx x = expand_normal (arg);
      if (i != constant)
	{
	  gcc_assert (nargs < 3);
	  args[nargs++] = force_reg (TYPE_MODE (TREE_TYPE (arg)), x);
	}
      else if (CONST_INT_P (x) && IN_RANGE (INTVAL (x), low, high))
	imm = INTVAL (x);
      else
	{
	  error_at (EXPR_LOCATION (exp),
		    "argument %d to the built-in must be a constant"
		    " in range %d to %d", i + 1, low, high);
	  return target;
	}
    }

  rtx x, number = GEN_INT (op), constant_rtx = GEN_INT (imm);
  switch (kind)
    {
    /* An insn with the registers, the number of the function and the
       immediate.  With VFPU_OP_LANES, the result can replace an operand.  */
    case VFPU_OP_LANES:
    case VFPU_OP_APART:
    case VFPU_OP_RANDOM:
      {
	rtvec v = rtvec_alloc (nargs + 2);
	for (int i = 0; i < nargs; i++)
	  RTVEC_ELT (v, i) = args[i];
	RTVEC_ELT (v, nargs) = number;
	RTVEC_ELT (v, nargs + 1) = constant_rtx;
	x = (kind == VFPU_OP_RANDOM
	     ? gen_rtx_UNSPEC_VOLATILE (mode, v, UNSPEC_VFPU_RANDOM)
	     : gen_rtx_UNSPEC (mode, v, kind == VFPU_OP_LANES
			       ? UNSPEC_VFPU_LANES : UNSPEC_VFPU_APART));
	break;
      }

    case VFPU_OP_CMP:
      x = gen_rtx_UNSPEC (mode, gen_rtvec (4, args[0], args[1], number,
					   constant_rtx),
			  UNSPEC_VFPU_CMPCC);
      emit_insn (gen_rtx_PARALLEL
		 (VOIDmode,
		  gen_rtvec (2, gen_rtx_SET (target, x),
			     gen_rtx_CLOBBER (VOIDmode,
					      gen_rtx_REG (CCVFmode,
							   VFPU_CC_REGNUM)))));
      return target;

    /* The product of a vector, or of all the elements of a matrix, and of a
       number.  A 3x3 matrix is treated as a 4x4 one, whose other elements
       are undefined.  */
    case VFPU_OP_SCALE:
      if (mode == V16SFmode)
	{
	  emit_insn (gen_vfpu_vmscl_q (target, args[0], args[1]));
	  return target;
	}
      x = gen_rtx_MULT (mode, args[0], gen_rtx_VEC_DUPLICATE (mode, args[1]));
      break;

    case VFPU_OP_MTRN:
      x = mips_vfpu_transposed (args[0]);
      break;

    /* The product of two matrices.  IMM & 1 transposes the first one, IMM & 2
       the second one.  */
    case VFPU_OP_MMUL:
      x = gen_rtx_UNSPEC (mode,
			  gen_rtvec (2, imm & 1 ? mips_vfpu_transposed (args[0])
				     : args[0],
				     imm & 2 ? mips_vfpu_transposed (args[1])
				     : args[1]),
			  op == VFPU_OP_vmmul_q
			  ? UNSPEC_VFPU_MMUL : UNSPEC_VFPU_MMUL3);
      break;

    /* The product of a matrix, which IMM & 1 transposes, and of a vector.  */
    case VFPU_OP_TFM:
      if (GET_MODE (args[1]) == V2SFmode)
	{
	  /* The instruction reads three registers.  */
	  rtx v = gen_reg_rtx (V4SFmode);
	  emit_clobber (v);
	  emit_move_insn (mips_vfpu_part (V2SFmode, v, 0), args[1]);
	  args[1] = v;
	}
      x = gen_rtx_UNSPEC (mode,
			  gen_rtvec (2, imm & 1 ? mips_vfpu_transposed (args[0])
				     : args[0], args[1]),
			  op == VFPU_OP_vtfm4_q ? UNSPEC_VFPU_TFM4
			  : op == VFPU_OP_vtfm3_t ? UNSPEC_VFPU_TFM3
			  : op == VFPU_OP_vhtfm4_q ? UNSPEC_VFPU_HTFM4
			  : UNSPEC_VFPU_HTFM3);
      break;

    case VFPU_OP_MMUL2:
    case VFPU_OP_TFM2:
      mips_vfpu_expand_product2 (target, args[0], args[1], imm);
      return target;

    case VFPU_OP_SEED:
      emit_insn (gen_vfpu_seed (args[0]));
      return target;

    case VFPU_OP_MFVC:
      emit_insn (gen_vfpu_read_control (target, constant_rtx));
      return target;

    case VFPU_OP_MTVC:
      emit_insn (gen_vfpu_write_control (args[0], constant_rtx));
      return target;

    default:
      gcc_unreachable ();
    }
  emit_insn (gen_rtx_SET (target, x));
  return target;
}
