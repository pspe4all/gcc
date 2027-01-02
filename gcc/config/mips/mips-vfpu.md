;; Machine description for the VFPU, the vector unit of the PSP's Allegrex.
;; Copyright (C) 2026 hlide

;; This file is part of GCC.

;; GCC is free software; you can redistribute it and/or modify
;; it under the terms of the GNU General Public License as published by
;; the Free Software Foundation; either version 3, or (at your option)
;; any later version.

;; GCC is distributed in the hope that it will be useful,
;; but WITHOUT ANY WARRANTY; without even the implied warranty of
;; MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
;; GNU General Public License for more details.

;; You should have received a copy of the GNU General Public License
;; along with GCC; see the file COPYING3.  If not see
;; <http://www.gnu.org/licenses/>.

;; This file comes before the scalar floating-point patterns of mips.md:
;; with -mvfpu-scalar, the SFmode patterns below must be tried first.

;; A prefix instruction and the instruction that it changes are always in
;; the same insn, whose insn_count is 2, so that no branch gets the pair in
;; its delay slot.

(define_constants
  [(VFPU_CC_REGNUM		316)])

(define_c_enum "unspec" [
  UNSPEC_VFPU_CMP
  UNSPEC_VFPU_CMOV
  UNSPEC_VFPU_NEG
  UNSPEC_VFPU_ABS
  UNSPEC_VFPU_ADD
  UNSPEC_VFPU_SUB
  UNSPEC_VFPU_MUL
  UNSPEC_VFPU_CONST
  UNSPEC_VFPU_DOT
  UNSPEC_VFPU_DOT3
  UNSPEC_VFPU_HDP
  UNSPEC_VFPU_FAD
  UNSPEC_VFPU_AVG
  UNSPEC_VFPU_CRSP
  UNSPEC_VFPU_QMUL
  UNSPEC_VFPU_MMUL
  UNSPEC_VFPU_MMUL3
  UNSPEC_VFPU_TFM4
  UNSPEC_VFPU_HTFM4
  UNSPEC_VFPU_TFM3
  UNSPEC_VFPU_ROT
  UNSPEC_VFPU_GETROW
  UNSPEC_VFPU_SETROW
  UNSPEC_VFPU_RCP
  UNSPEC_VFPU_NRCP
  UNSPEC_VFPU_RSQ
  UNSPEC_VFPU_SQRT
  UNSPEC_VFPU_SIN
  UNSPEC_VFPU_NSIN
  UNSPEC_VFPU_COS
  UNSPEC_VFPU_ASIN
  UNSPEC_VFPU_EXP2
  UNSPEC_VFPU_REXP2
  UNSPEC_VFPU_LOG2
  UNSPEC_VFPU_SAT0
  UNSPEC_VFPU_SAT1
  UNSPEC_VFPU_SGN
  UNSPEC_VFPU_OCP
  UNSPEC_VFPU_HTFM3
  UNSPEC_VFPU_LANES
  UNSPEC_VFPU_APART
  UNSPEC_VFPU_CMPCC
  UNSPEC_VFPU_RANDOM
  UNSPEC_VFPU_SEED
  UNSPEC_VFPU_MFVC
  UNSPEC_VFPU_MTVC
  UNSPEC_VFPU_MOVE
  UNSPEC_VFPU_SWIZZLE
  UNSPEC_VFPU_ROWS
  UNSPEC_VFPU_ROWS_APART
])

;; ---------------------------------------------------------------------
;; Iterators
;; ---------------------------------------------------------------------

;; Pairs and quads.
(define_mode_iterator VFV [V2SF V4SF])

;; The same, and scalars.
(define_mode_iterator VFSV [SF V2SF V4SF])

;; Every mode of more than one register.
(define_mode_iterator VFALL [V2SF V4SF V16SF V2SI V4SI V16SI])

;; Those that a conditional move can handle.
(define_mode_iterator VFCOND [V2SF V4SF V2SI V4SI])

;; Quads.
(define_mode_iterator VF4 [V4SF V4SI])

;; Those whose moves are split after reload.
(define_mode_iterator VFSPLIT [V2SF V2SI V16SF V16SI])

;; Masks, held in VFPU_CC.
(define_mode_iterator VFMASK [V2BI V4BI])

;; The arithmetic of every floating-point mode, for the expanders that the
;; VFPU shares with the FPU, paired single and MSA.
(define_mode_iterator ARITHF
  [(SF "TARGET_HARD_FLOAT")
   (DF "TARGET_HARD_FLOAT && TARGET_DOUBLE_FLOAT")
   (V2SF "TARGET_HARD_FLOAT && (TARGET_PAIRED_SINGLE_FLOAT || TARGET_VFPU)")
   (V4SF "ISA_HAS_MSA || TARGET_VFPU")
   (V2DF "ISA_HAS_MSA")])

;; The vectors among them.
(define_mode_iterator VARITHF
  [(V2SF "TARGET_VFPU") (V4SF "ISA_HAS_MSA || TARGET_VFPU")
   (V2DF "ISA_HAS_MSA")])

(define_mode_attr vsz [(SF "s") (V2SF "p") (V4SF "q")
		       (V2SI "p") (V4SI "q")])
(define_mode_attr vfmask [(V2SF "v2bi") (V4SF "v4bi")
			  (V2SI "v2bi") (V4SI "v4bi")])
(define_mode_attr VFMASK [(V2SF "V2BI") (V4SF "V4BI")
			  (V2SI "V2BI") (V4SI "V4BI")])
(define_mode_attr VFINT [(V2SF "V2SI") (V4SF "V4SI") (V2DF "V2DI")])
(define_mode_attr vfint [(V2SF "v2si") (V4SF "v4si") (V2DF "v2di")])
(define_mode_attr VFDOUBLE [(V2SF "V4SF") (V4SF "V8SF")
			    (V2SI "V4SI") (V4SI "V8SI")])
(define_mode_attr VFELT [(V2SF "SF") (V4SF "SF") (V16SF "SF")
			 (V2SI "SI") (V4SI "SI") (V16SI "SI")])
(define_mode_attr vfelt [(V2SF "sf") (V4SF "sf") (V16SF "sf")
			 (V2SI "si") (V4SI "si") (V16SI "si")])
(define_mode_attr vfall [(V2BI "3") (V4BI "15")])

(define_code_iterator vfpu_arith [plus minus mult])
(define_code_iterator vfpu_addsub [plus minus])
(define_code_iterator vfpu_minmax [smin smax])
(define_code_iterator vfpu_sign [neg abs])
(define_code_iterator vfpu_logic [and ior xor])

(define_code_attr vfpu_insn [(plus "vadd") (minus "vsub") (mult "vmul")
			     (smin "vmin") (smax "vmax")
			     (neg "vneg") (abs "vabs")
			     (and "and") (ior "or") (xor "xor")])
(define_code_attr vfpu_fpu [(plus "add") (minus "sub") (mult "mul")
			    (neg "neg") (abs "abs")])
(define_code_attr vfpu_optab [(plus "add") (minus "sub") (mult "mul")
			      (smin "smin") (smax "smax")
			      (neg "neg") (abs "abs")
			      (and "and") (ior "ior") (xor "xor")])
(define_code_attr vfpu_fputype [(plus "fadd") (minus "fadd") (mult "fmul")])
(define_code_attr vfpu_comm [(plus "%") (minus "") (mult "%")])

;; Changes of sign that mips-vfpu-lanes.cc puts in the VFPU.
(define_int_iterator VFPU_SIGN [UNSPEC_VFPU_NEG UNSPEC_VFPU_ABS])
(define_int_attr vfpu_sign_name [(UNSPEC_VFPU_NEG "neg")
				 (UNSPEC_VFPU_ABS "abs")])

;; Functions of one operand, lane by lane.
(define_int_iterator VFPU_FN
  [UNSPEC_VFPU_RCP UNSPEC_VFPU_NRCP UNSPEC_VFPU_RSQ UNSPEC_VFPU_SQRT
   UNSPEC_VFPU_SIN UNSPEC_VFPU_NSIN UNSPEC_VFPU_COS UNSPEC_VFPU_ASIN
   UNSPEC_VFPU_EXP2 UNSPEC_VFPU_REXP2 UNSPEC_VFPU_LOG2
   UNSPEC_VFPU_SAT0 UNSPEC_VFPU_SAT1 UNSPEC_VFPU_SGN UNSPEC_VFPU_OCP])
(define_int_attr vfpu_fn
  [(UNSPEC_VFPU_RCP "rcp") (UNSPEC_VFPU_NRCP "nrcp") (UNSPEC_VFPU_RSQ "rsq")
   (UNSPEC_VFPU_SQRT "sqrt") (UNSPEC_VFPU_SIN "sin")
   (UNSPEC_VFPU_NSIN "nsin") (UNSPEC_VFPU_COS "cos")
   (UNSPEC_VFPU_ASIN "asin") (UNSPEC_VFPU_EXP2 "exp2")
   (UNSPEC_VFPU_REXP2 "rexp2") (UNSPEC_VFPU_LOG2 "log2")
   (UNSPEC_VFPU_SAT0 "sat0") (UNSPEC_VFPU_SAT1 "sat1")
   (UNSPEC_VFPU_SGN "sgn") (UNSPEC_VFPU_OCP "ocp")])

;; ---------------------------------------------------------------------
;; Attributes
;; ---------------------------------------------------------------------

;; How long an instruction takes; allegrex.md tells what each value means.
(define_attr "vfpu_time"
  "no,move,cmp,arith,arith4,dot,long2,long3,long4,long9,long16,scale2,scale3,
   scale4,copy2,copy3,copy4,div1,div2,div3,div4,random1,random2,random3,
   random4,to,load,load4,from,from2,store,store2,store4"
  (cond [(and (eq_attr "type" "vfpu_move")
	      (eq_attr "insn_count" "2")) (const_string "copy2")
	 (eq_attr "type" "vfpu_move") (const_string "move")
	 (eq_attr "type" "vfpu_arith") (const_string "arith")
	 (eq_attr "type" "vfpu_dot") (const_string "dot")
	 (eq_attr "type" "vfpu_func,vfpu_tfm") (const_string "long4")
	 (eq_attr "type" "vfpu_mmul") (const_string "long16")
	 (eq_attr "type" "vfpu_div") (const_string "div1")]
	(const_string "no")))
(define_mode_attr vfdiv [(V2SF "div2") (V4SF "div4")])

;; Whether the quads that the instruction reads and writes can be rows of
;; matrices: "apart" if the result can't share a register with an operand.
(define_attr "vfpu_row" "no,any,apart" (const_string "no"))

;; ---------------------------------------------------------------------
;; Moves
;; ---------------------------------------------------------------------

(define_insn "*movsf_vfpu"
  [(set (match_operand:SF 0 "nonimmediate_operand"
	 "=f,f,f,m,m,*f,*d,*d,*d,*m,?Yv,?Yv,?Yv,?m,?Yv,?*d,*d")
	(match_operand:SF 1 "move_operand"
	 "f,G,m,f,G,*d,*f,*G*d,*m,*d,Yv,GYq,m,Yv,*d,Yv,*Yq"))]
  "TARGET_VFPU
   && (register_operand (operands[0], SFmode)
       || reg_or_0_operand (operands[1], SFmode))"
  { return mips_output_move (operands[0], operands[1]); }
  [(set_attr "vfpu_time" "no,no,no,no,no,no,no,no,no,no,move,arith,load,store,to,from,no")
   (set_attr "move_type" "fmove,mtc,fpload,fpstore,store,mtc,mfc,move,load,store,fmove,fmove,fpload,fpstore,mtc,mfc,const")
   (set_attr "insn_count" "*,*,*,*,*,*,*,*,*,*,1,1,*,*,1,1,2")
   (set_attr "mode" "SF")])

(define_expand "mov<mode>"
  [(set (match_operand:VFALL 0)
	(match_operand:VFALL 1))]
  "mips_vector_moves_p (<MODE>mode)"
{
  if (mips_legitimize_move (<MODE>mode, operands[0], operands[1]))
    DONE;
})

(define_expand "movmisalign<mode>"
  [(set (match_operand:VFALL 0)
	(match_operand:VFALL 1))]
  "TARGET_VFPU || MSA_SUPPORTED_MODE_P (<MODE>mode)"
{
  if (TARGET_VFPU)
    {
      mips_vfpu_expand_misaligned_move (operands[0], operands[1]);
      DONE;
    }
  if (mips_legitimize_move (<MODE>mode, operands[0], operands[1]))
    DONE;
})

;; Pairs can also be in GPRs, for the structures that contain just a pair.
(define_mode_iterator VFPAIR [V2SF V2SI])
(define_insn "*mov<mode>_vfpu"
  [(set (match_operand:VFPAIR 0 "nonimmediate_operand"
	 "=Yv,Yv,Yv,Yv,m,*d,*d,*d,*m,Yv")
	(match_operand:VFPAIR 1 "move_operand"
	 "Yv,Yo,Yk,m,Yv,*dYG,*m,Yv,*dYG,*d"))]
  "TARGET_VFPU
   && (register_operand (operands[0], <MODE>mode)
       || reg_or_0_operand (operands[1], <MODE>mode))"
{
  const char *templ = mips_vfpu_output_move (operands[0], operands[1]);
  return templ ? templ : "#";
}
  [(set_attr "move_type" "fmove,fmove,fmove,fpload,fpstore,move,load,mfc,store,mtc")
   (set_attr "insn_count" "1,1,2,2,2,2,2,2,2,2")
   (set_attr "vfpu_time"
    "move,move,move,load,store2,no,no,from2,no,to")])

(define_mode_iterator VFQUAD [V4SF V4SI])
(define_insn "*mov<mode>_vfpu"
  [(set (match_operand:VFQUAD 0 "nonimmediate_operand" "=Yv,Yv,Yv,Yv,m")
	(match_operand:VFQUAD 1 "move_operand" "Yv,Yo,Yk,m,Yv"))]
  "TARGET_VFPU
   && (register_operand (operands[0], <MODE>mode)
       || register_operand (operands[1], <MODE>mode))"
  { return mips_vfpu_output_move (operands[0], operands[1]); }
  [(set_attr "move_type" "fmove,fmove,fmove,fpload,fpstore")
   (set_attr "vfpu_time" "move,move,move,load,store")
   (set_attr "insn_count" "1,1,2,1,1")])

(define_mode_iterator VFMATRIX [V16SF V16SI])
(define_insn "*mov<mode>_vfpu"
  [(set (match_operand:VFMATRIX 0 "nonimmediate_operand" "=Yv,Yv,Yv,m")
	(match_operand:VFMATRIX 1 "move_operand" "Yv,Yo,m,Yv"))]
  "TARGET_VFPU
   && (register_operand (operands[0], <MODE>mode)
       || register_operand (operands[1], <MODE>mode))"
  { return mips_vfpu_output_move (operands[0], operands[1]); }
  [(set_attr "type" "vfpu_tfm,vfpu_tfm,fpload,fpstore")
   (set_attr "vfpu_time" "copy4,copy4,load4,store4")
   (set_attr "insn_count" "1,1,4,4")])

(define_split
  [(set (match_operand:VFSPLIT 0 "nonimmediate_operand")
	(match_operand:VFSPLIT 1 "move_operand"))]
  "TARGET_VFPU && reload_completed
   && mips_vfpu_split_move_p (operands[0], operands[1])"
  [(const_int 0)]
{
  mips_vfpu_split_move (operands[0], operands[1]);
  DONE;
})

(define_expand "mov<mode>"
  [(set (match_operand:VFMASK 0)
	(match_operand:VFMASK 1))]
  "TARGET_VFPU"
{
  if (!register_operand (operands[0], <MODE>mode)
      && !reg_or_0_operand (operands[1], <MODE>mode))
    operands[1] = force_reg (<MODE>mode, operands[1]);
})

(define_insn "*mov<mode>_vfpu"
  [(set (match_operand:VFMASK 0 "nonimmediate_operand" "=Ym,d,d,d,d,m")
	(match_operand:VFMASK 1 "general_operand" "dYG,Ym,d,i,m,dYG"))]
  "TARGET_VFPU
   && (register_operand (operands[0], <MODE>mode)
       || reg_or_0_operand (operands[1], <MODE>mode))"
  { return mips_vfpu_output_mask_move (operands[0], operands[1]); }
  [(set_attr "move_type" "mtc,mfc,move,const,load,store")
   (set_attr "vfpu_time" "to,from2,no,no,no,no")
   (set_attr "insn_count" "1,2,1,1,1,1")])

;; ---------------------------------------------------------------------
;; Parts of vectors.  Every lane is a register, so subregs do it all.
;; ---------------------------------------------------------------------

(define_expand "vec_init<mode><vfelt>"
  [(match_operand:VFALL 0 "register_operand")
   (match_operand 1 "")]
  "mips_vector_moves_p (<MODE>mode)"
{
  if (TARGET_VFPU)
    mips_vfpu_expand_vector_init (operands[0], operands[1]);
  else
    mips_expand_vector_init (operands[0], operands[1]);
  DONE;
})

(define_mode_iterator VFNEW [V16SF V2SI V16SI])
(define_expand "vec_set<mode>"
  [(match_operand:VFNEW 0 "register_operand")
   (match_operand:<VFELT> 1 "register_operand")
   (match_operand 2 "const_int_operand")]
  "TARGET_VFPU"
{
  mips_vfpu_expand_lane (operands[0], operands[1], INTVAL (operands[2]), true);
  DONE;
})

(define_expand "vec_extract<mode><vfelt>"
  [(match_operand:<VFELT> 0 "register_operand")
   (match_operand:VFNEW 1 "register_operand")
   (match_operand 2 "const_int_operand")]
  "TARGET_VFPU"
{
  mips_vfpu_expand_lane (operands[1], operands[0], INTVAL (operands[2]),
			 false);
  DONE;
})

(define_insn "*vfpu_dup<mode>"
  [(set (match_operand:VFCOND 0 "register_operand" "=Yv")
	(vec_duplicate:VFCOND
	  (match_operand:<VFELT> 1 "register_operand" "Yv")))]
  "TARGET_VFPU"
  { return mips_vfpu_output_dup (operands); }
  [(set_attr "type" "vfpu_move")
   (set_attr "insn_count" "2")])

(define_insn "*vfpu_perm1<mode>"
  [(set (match_operand:VFCOND 0 "register_operand" "=Yv")
	(vec_select:VFCOND
	  (match_operand:VFCOND 1 "register_operand" "Yv")
	  (match_operand 2 "vfpu_parallel_operand" "")))]
  "TARGET_VFPU"
  { return mips_vfpu_output_perm (operands[2], true); }
  [(set_attr "type" "vfpu_move")
   (set_attr "insn_count" "2")
   (set_attr "vfpu_row" "any")])

;; A vector made of numbers.  mips-vfpu-lanes.cc replaces it, long before the
;; register allocator.
(define_insn "vfpu_vector"
  [(set (match_operand:V4SF 0 "register_operand" "=Yv")
	(vec_concat:V4SF
	  (vec_concat:V2SF (match_operand:SF 1 "register_operand" "Yv")
			   (match_operand:SF 2 "register_operand" "Yv"))
	  (vec_concat:V2SF (match_operand:SF 3 "register_operand" "Yv")
			   (match_operand:SF 4 "register_operand" "Yv"))))]
  "TARGET_VFPU"
  { gcc_unreachable (); })

;; A copy with a prefix that changes signs or puts constants: see
;; mips_vfpu_output_swizzle for operand 2.
(define_insn "vfpu_swizzle"
  [(set (match_operand:V4SF 0 "register_operand" "=Yv")
	(unspec:V4SF [(match_operand:V4SF 1 "register_operand" "Yv")
		      (match_operand 2 "const_int_operand" "")]
		     UNSPEC_VFPU_SWIZZLE))]
  "TARGET_VFPU"
  { return mips_vfpu_output_swizzle (INTVAL (operands[2])); }
  [(set_attr "type" "vfpu_move")
   (set_attr "insn_count" "2")
   (set_attr "vfpu_row" "any")])

(define_insn "*vfpu_perm2<mode>"
  [(set (match_operand:VFCOND 0 "register_operand" "=&Yv")
	(vec_select:VFCOND
	  (vec_concat:<VFDOUBLE>
	    (match_operand:VFCOND 1 "register_operand" "0Yv")
	    (match_operand:VFCOND 2 "register_operand" "Yv"))
	  (match_operand 3 "vfpu_parallel_operand" "")))]
  "TARGET_VFPU"
  { return mips_vfpu_output_perm (operands[3], false); }
  [(set_attr "type" "vfpu_move")
   (set_attr "insn_count" "5")])

;; ---------------------------------------------------------------------
;; Arithmetic
;; ---------------------------------------------------------------------

(define_expand "<vfpu_optab><mode>3"
  [(set (match_operand:ARITHF 0 "register_operand")
	(vfpu_arith:ARITHF (match_operand:ARITHF 1 "register_operand")
			   (match_operand:ARITHF 2 "register_operand")))]
  "")

(define_insn "*<vfpu_optab>sf3_vfpu"
  [(set (match_operand:SF 0 "register_operand" "=f,Yv")
	(vfpu_arith:SF (match_operand:SF 1 "register_operand" "<vfpu_comm>f,Yv")
		       (match_operand:SF 2 "register_operand" "f,Yv")))]
  "TARGET_VFPU_SCALAR"
  "@
   <vfpu_fpu>.s\t%0,%1,%2
   <vfpu_insn>.s\t%0,%1,%2"
  [(set_attr "vfpu_time" "no,arith")
   (set_attr "type" "<vfpu_fputype>,vfpu_arith")
   (set_attr "mode" "SF")])

;; The same without -mvfpu-scalar, where mips-vfpu-lanes.cc wants them.
(define_int_iterator VFPU_NUMBER [UNSPEC_VFPU_ADD UNSPEC_VFPU_SUB
				  UNSPEC_VFPU_MUL])
(define_int_attr vfpu_number [(UNSPEC_VFPU_ADD "add") (UNSPEC_VFPU_SUB "sub")
			      (UNSPEC_VFPU_MUL "mul")])

;; A constant for them: any other SFmode constant would go through the FPU.
(define_insn "vfpu_constsf"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:SF 1 "const_double_operand" "GYq")]
		   UNSPEC_VFPU_CONST))]
  "TARGET_VFPU
   && (operands[1] == CONST0_RTX (SFmode)
       || mips_vfpu_half_constant_p (operands[1]))"
  { return mips_vfpu_output_move (operands[0], operands[1]); }
  [(set_attr "vfpu_time" "arith")
   (set_attr "type" "vfpu_arith")])

(define_insn "vfpu_<vfpu_number>sf"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:SF 1 "register_operand" "Yv")
		    (match_operand:SF 2 "register_operand" "Yv")]
		   VFPU_NUMBER))]
  "TARGET_VFPU"
  "v<vfpu_number>.s\t%0,%1,%2"
  [(set_attr "vfpu_time" "arith")
   (set_attr "type" "vfpu_arith")])

(define_insn "*<vfpu_optab><mode>3_vfpu"
  [(set (match_operand:VFV 0 "register_operand" "=Yv")
	(vfpu_arith:VFV (match_operand:VFV 1 "register_operand" "<vfpu_comm>Yv")
			(match_operand:VFV 2 "register_operand" "Yv")))]
  "TARGET_VFPU"
  "<vfpu_insn>.<vsz>\t%0,%1,%2"
  [(set_attr "type" "vfpu_arith")
   (set_attr "vfpu_row" "any")])

;; A matrix plus, minus or times another, element by element.
(define_insn "<vfpu_optab>v16sf3"
  [(set (match_operand:V16SF 0 "register_operand" "=Yv")
	(vfpu_arith:V16SF (match_operand:V16SF 1 "register_operand" "<vfpu_comm>Yv")
			  (match_operand:V16SF 2 "register_operand" "Yv")))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_parts ("<vfpu_insn>.q\t%0,%1,%2", operands, 3,
				 V4SFmode);
}
  [(set_attr "vfpu_time" "arith4")
   (set_attr "type" "vfpu_arith")
   (set_attr "insn_count" "4")])

(define_insn "*vfpu_scale<mode>"
  [(set (match_operand:VFV 0 "register_operand" "=Yv")
	(mult:VFV (vec_duplicate:VFV (match_operand:SF 1 "register_operand" "Yv"))
		  (match_operand:VFV 2 "register_operand" "Yv")))]
  "TARGET_VFPU"
  "vscl.<vsz>\t%0,%2,%1"
  [(set_attr "type" "vfpu_arith")
   (set_attr "vfpu_row" "any")])

(define_insn "*vfpu_scale<mode>_2"
  [(set (match_operand:VFV 0 "register_operand" "=Yv")
	(mult:VFV (match_operand:VFV 2 "register_operand" "Yv")
		  (vec_duplicate:VFV (match_operand:SF 1 "register_operand" "Yv"))))]
  "TARGET_VFPU"
  "vscl.<vsz>\t%0,%2,%1"
  [(set_attr "type" "vfpu_arith")
   (set_attr "vfpu_row" "any")])

(define_expand "<vfpu_optab><mode>2"
  [(set (match_operand:ARITHF 0 "register_operand")
	(vfpu_sign:ARITHF (match_operand:ARITHF 1 "register_operand")))]
  "VFPU_ARITH_MODE_P (<MODE>mode)
   || (GET_MODE_SIZE (<MODE>mode) == 16
       ? <CODE> == NEG
       : MIPS_SIGN_INSNS_P (<MODE>mode)
	 || (<MODE>mode == SFmode && TARGET_VFPU))"
{
  /* mips-vfpu-lanes.cc chooses between the VFPU and integers.  */
  if (<MODE>mode == SFmode
      && !VFPU_ARITH_MODE_P (SFmode)
      && !MIPS_SIGN_INSNS_P (SFmode)
      && !(optimize && currently_expanding_to_rtl))
    FAIL;
})

(define_insn "*<vfpu_optab>sf2_vfpu"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(vfpu_sign:SF (match_operand:SF 1 "register_operand" "Yv")))]
  "TARGET_VFPU && !MIPS_SIGN_INSNS_P (SFmode)"
  "<vfpu_insn>.s\t%0,%1"
  [(set_attr "type" "vfpu_move")])

(define_insn "vfpu_<vfpu_sign_name>sf"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:SF 1 "register_operand" "Yv")] VFPU_SIGN))]
  "TARGET_VFPU"
  "v<vfpu_sign_name>.s\t%0,%1"
  [(set_attr "type" "vfpu_move")])

(define_insn "*<vfpu_optab>sf2_vfpu_fpu"
  [(set (match_operand:SF 0 "register_operand" "=f,Yv")
	(vfpu_sign:SF (match_operand:SF 1 "register_operand" "f,Yv")))]
  "TARGET_VFPU && MIPS_SIGN_INSNS_P (SFmode)"
  "@
   <vfpu_fpu>.s\t%0,%1
   <vfpu_insn>.s\t%0,%1"
  [(set_attr "vfpu_time" "no,move")
   (set_attr "type" "fneg,vfpu_move")
   (set_attr "mode" "SF")])

(define_insn "*<vfpu_optab><mode>2_vfpu"
  [(set (match_operand:VFV 0 "register_operand" "=Yv")
	(vfpu_sign:VFV (match_operand:VFV 1 "register_operand" "Yv")))]
  "TARGET_VFPU"
  "<vfpu_insn>.<vsz>\t%0,%1"
  [(set_attr "type" "vfpu_move")
   (set_attr "vfpu_row" "any")])

(define_insn "<vfpu_optab>v16sf2"
  [(set (match_operand:V16SF 0 "register_operand" "=Yv")
	(vfpu_sign:V16SF (match_operand:V16SF 1 "register_operand" "Yv")))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_parts ("<vfpu_insn>.q\t%0,%1", operands, 2,
				 V4SFmode);
}
  [(set_attr "vfpu_time" "arith4")
   (set_attr "type" "vfpu_move")
   (set_attr "insn_count" "4")])

(define_expand "<vfpu_optab><mode>3"
  [(set (match_operand:ARITHF 0 "register_operand")
	(vfpu_minmax:ARITHF (match_operand:ARITHF 1 "register_operand")
			    (match_operand:ARITHF 2 "register_operand")))]
  "VFPU_ARITH_MODE_P (<MODE>mode)
   || (GET_MODE_NUNITS (<MODE>mode) == 1
       ? ISA_HAS_FMIN_FMAX
       : GET_MODE_SIZE (<MODE>mode) == 16 || TARGET_PAIRED_SINGLE_FLOAT)"
{
  if (<MODE>mode == V2SFmode && !TARGET_VFPU)
    {
      mips_expand_vcondv2sf (operands[0], operands[1], operands[2], LE,
			     operands[<CODE> == SMIN ? 1 : 2],
			     operands[<CODE> == SMIN ? 2 : 1]);
      DONE;
    }
})

(define_insn "*<vfpu_optab><mode>3_vfpu"
  [(set (match_operand:VFSV 0 "register_operand" "=Yv")
	(vfpu_minmax:VFSV (match_operand:VFSV 1 "register_operand" "%Yv")
			  (match_operand:VFSV 2 "register_operand" "Yv")))]
  "VFPU_ARITH_MODE_P (<MODE>mode)"
  "<vfpu_insn>.<vsz>\t%0,%1,%2"
  [(set_attr "type" "vfpu_arith")
   (set_attr "vfpu_row" "any")])

;; vdiv.p, vdiv.t and vdiv.q can spoil the load that follows them: vectors
;; are divided lane by lane.
(define_expand "div<mode>3"
  [(set (match_operand:ARITHF 0 "register_operand")
	(div:ARITHF (match_operand:ARITHF 1 "reg_or_1_operand")
		    (match_operand:ARITHF 2 "register_operand")))]
  "VFPU_ARITH_MODE_P (<MODE>mode) || <divide_condition>"
{
  if (const_1_operand (operands[1], <MODE>mode)
      && (VFPU_ARITH_MODE_P (<MODE>mode)
	  || !(ISA_HAS_FP_RECIP_RSQRT (<MODE>mode)
	       && flag_unsafe_math_optimizations)))
    operands[1] = force_reg (<MODE>mode, operands[1]);

  if (TARGET_VFPU && VECTOR_MODE_P (<MODE>mode) && flag_reciprocal_math)
    {
      rtx x = gen_reg_rtx (<MODE>mode);
      emit_insn (gen_rtx_SET (x, gen_rtx_UNSPEC (<MODE>mode,
						 gen_rtvec (1, operands[2]),
						 UNSPEC_VFPU_RCP)));
      emit_insn (gen_mul<mode>3 (operands[0], operands[1], x));
      DONE;
    }
})

(define_insn "*divsf3_vfpu"
  [(set (match_operand:SF 0 "register_operand" "=f,Yv")
	(div:SF (match_operand:SF 1 "register_operand" "f,Yv")
		(match_operand:SF 2 "register_operand" "f,Yv")))]
  "TARGET_VFPU_SCALAR"
  "@
   div.s\t%0,%1,%2
   vdiv.s\t%0,%1,%2"
  [(set_attr "vfpu_time" "no,div1")
   (set_attr "type" "fdiv,vfpu_div")
   (set_attr "mode" "SF")])

(define_insn "*div<mode>3_vfpu"
  [(set (match_operand:VFV 0 "register_operand" "=Yv")
	(div:VFV (match_operand:VFV 1 "register_operand" "Yv")
		 (match_operand:VFV 2 "register_operand" "Yv")))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_parts ("vdiv.s\t%0,%1,%2", operands, 3, SFmode);
}
  [(set_attr "vfpu_time" "<vfdiv>")
   (set_attr "type" "vfpu_div")
   (set (attr "insn_count")
	(if_then_else (match_test "<MODE>mode == V2SFmode")
		      (const_int 2) (const_int 4)))])

;; vsqrt isn't exact.
(define_expand "sqrt<mode>2"
  [(set (match_operand:ARITHF 0 "register_operand")
	(sqrt:ARITHF (match_operand:ARITHF 1 "register_operand")))]
  "VFPU_ARITH_MODE_P (<MODE>mode)
   ? <MODE>mode == SFmode || flag_unsafe_math_optimizations
   : <sqrt_condition>"
{
  if (VFPU_ARITH_MODE_P (<MODE>mode) && flag_unsafe_math_optimizations)
    {
      emit_insn (gen_rtx_SET (operands[0],
			      gen_rtx_UNSPEC (<MODE>mode,
					      gen_rtvec (1, operands[1]),
					      UNSPEC_VFPU_SQRT)));
      DONE;
    }
})

(define_insn "vfpu_v<vfpu_fn>_<vsz>"
  [(set (match_operand:VFSV 0 "register_operand" "=Yv")
	(unspec:VFSV [(match_operand:VFSV 1 "register_operand" "Yv")]
		     VFPU_FN))]
  "TARGET_VFPU"
  "v<vfpu_fn>.<vsz>\t%0,%1"
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_name_time (\"v<vfpu_fn>_<vsz>\"))"))
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "apart")])

(define_insn "vfpu_vrot_<vsz>"
  [(set (match_operand:VFV 0 "register_operand" "=&Yv")
	(unspec:VFV [(match_operand:SF 1 "register_operand" "Yv")
		     (match_operand:SI 2 "const_uimm5_operand" "")]
		    UNSPEC_VFPU_ROT))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rot (GET_MODE_NUNITS (<MODE>mode),
				 INTVAL (operands[2])); }
  [(set_attr "vfpu_time" "long2")
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "apart")])

;; ---------------------------------------------------------------------
;; Conversions
;; ---------------------------------------------------------------------

(define_expand "float<vfint><mode>2"
  [(set (match_operand:VARITHF 0 "register_operand")
	(float:VARITHF (match_operand:<VFINT> 1 "register_operand")))]
  "")

(define_insn "*float<mode>2_vfpu"
  [(set (match_operand:VFV 0 "register_operand" "=Yv")
	(float:VFV (match_operand:<VFINT> 1 "register_operand" "Yv")))]
  "TARGET_VFPU"
  "vi2f.<vsz>\t%0,%1,0"
  [(set_attr "type" "vfpu_arith")
   (set_attr "vfpu_row" "any")])

(define_expand "fix_trunc<mode><vfint>2"
  [(set (match_operand:<VFINT> 0 "register_operand")
	(fix:<VFINT> (match_operand:VARITHF 1 "register_operand")))]
  "")

(define_insn "*fix_trunc<mode>2_vfpu"
  [(set (match_operand:<VFINT> 0 "register_operand" "=Yv")
	(fix:<VFINT> (match_operand:VFV 1 "register_operand" "Yv")))]
  "TARGET_VFPU"
  "vf2iz.<vsz>\t%0,%1,0"
  [(set_attr "type" "vfpu_arith")
   (set_attr "vfpu_row" "any")])

;; ---------------------------------------------------------------------
;; Sums and products of vectors
;; ---------------------------------------------------------------------

(define_insn "vfpu_vdot_<vsz>"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:VFV 1 "register_operand" "%Yv")
		    (match_operand:VFV 2 "register_operand" "Yv")]
		   UNSPEC_VFPU_DOT))]
  "TARGET_VFPU"
  "vdot.<vsz>\t%0,%1,%2"
  [(set_attr "type" "vfpu_dot")
   (set_attr "vfpu_row" "any")])

(define_insn "vfpu_vdot_t"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:V4SF 1 "register_operand" "%Yv")
		    (match_operand:V4SF 2 "register_operand" "Yv")]
		   UNSPEC_VFPU_DOT3))]
  "TARGET_VFPU"
  "vdot.t\t%0,%1,%2"
  [(set_attr "type" "vfpu_dot")
   (set_attr "vfpu_row" "any")])

(define_insn "vfpu_vhdp_q"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:V4SF 1 "register_operand" "Yv")
		    (match_operand:V4SF 2 "register_operand" "Yv")]
		   UNSPEC_VFPU_HDP))]
  "TARGET_VFPU"
  "vhdp.q\t%0,%1,%2"
  [(set_attr "type" "vfpu_dot")
   (set_attr "vfpu_row" "any")])

(define_insn "vfpu_vfad_<vsz>"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:VFV 1 "register_operand" "Yv")]
		   UNSPEC_VFPU_FAD))]
  "TARGET_VFPU"
  "vfad.<vsz>\t%0,%1"
  [(set_attr "type" "vfpu_dot")
   (set_attr "vfpu_row" "any")])

(define_insn "vfpu_vavg_<vsz>"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:VFV 1 "register_operand" "Yv")]
		   UNSPEC_VFPU_AVG))]
  "TARGET_VFPU"
  "vavg.<vsz>\t%0,%1"
  [(set_attr "type" "vfpu_dot")
   (set_attr "vfpu_row" "any")])

;; Only when the order of the additions doesn't matter.
(define_insn "*vfpu_fad_mult<mode>"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(mult:VFV (match_operand:VFV 1 "register_operand" "%Yv")
			      (match_operand:VFV 2 "register_operand" "Yv"))]
		   UNSPEC_VFPU_FAD))]
  "TARGET_VFPU"
  "vdot.<vsz>\t%0,%1,%2"
  [(set_attr "type" "vfpu_dot")
   (set_attr "vfpu_row" "any")])

(define_insn "vfpu_vcrsp_t"
  [(set (match_operand:V4SF 0 "register_operand" "=&Yv")
	(unspec:V4SF [(match_operand:V4SF 1 "register_operand" "Yv")
		      (match_operand:V4SF 2 "register_operand" "Yv")]
		     UNSPEC_VFPU_CRSP))]
  "TARGET_VFPU"
  "vcrsp.t\t%0,%1,%2"
  [(set_attr "vfpu_time" "long3")
   (set_attr "type" "vfpu_tfm")
   (set_attr "vfpu_row" "apart")])

(define_insn "vfpu_vqmul_q"
  [(set (match_operand:V4SF 0 "register_operand" "=&Yv")
	(unspec:V4SF [(match_operand:V4SF 1 "register_operand" "Yv")
		      (match_operand:V4SF 2 "register_operand" "Yv")]
		     UNSPEC_VFPU_QMUL))]
  "TARGET_VFPU"
  "vqmul.q\t%0,%1,%2"
  [(set_attr "type" "vfpu_tfm")
   (set_attr "vfpu_row" "apart")])

;; ---------------------------------------------------------------------
;; Comparisons
;; ---------------------------------------------------------------------

(define_expand "vec_cmp<mode><vfmask>"
  [(set (match_operand:<VFMASK> 0 "register_operand")
	(match_operator:<VFMASK> 1 "comparison_operator"
	  [(match_operand:VFV 2 "register_operand")
	   (match_operand:VFV 3 "register_operand")]))]
  "TARGET_VFPU"
{
  mips_vfpu_expand_vec_cmp (operands[0], GET_CODE (operands[1]),
			    operands[2], operands[3]);
  DONE;
})

(define_insn "*vfpu_cmp<mode>"
  [(set (match_operand:<VFMASK> 0 "register_operand" "=Ym")
	(unspec:<VFMASK> [(match_operand:VFV 1 "register_operand" "Yv")
			  (match_operand:VFV 2 "register_operand" "Yv")
			  (match_operand 3 "const_int_operand" "")]
			 UNSPEC_VFPU_CMP))]
  "TARGET_VFPU"
  { return mips_vfpu_output_cmp (*"<vsz>", INTVAL (operands[3])); }
  [(set_attr "vfpu_time" "cmp")
   (set_attr "type" "vfpu_move")
   (set_attr "vfpu_row" "any")])

(define_insn "*vfpu_cmpsf"
  [(set (match_operand:CCVF 0 "register_operand" "=Ym")
	(unspec:CCVF [(match_operand:SF 1 "register_operand" "Yv")
		      (match_operand:SF 2 "register_operand" "Yv")
		      (match_operand 3 "const_int_operand" "")]
		     UNSPEC_VFPU_CMP))]
  "TARGET_VFPU"
  { return mips_vfpu_output_cmp ('s', INTVAL (operands[3])); }
  [(set_attr "vfpu_time" "cmp")
   (set_attr "type" "vfpu_move")])

;; Assemblers that don't know that vcmp writes what bvt and bvf read would put
;; a vcmp in the delay slot of the branch, so don't leave that slot to them.
(define_insn "*vfpu_branch"
  [(set (pc)
	(if_then_else (ne (reg:CCVF VFPU_CC_REGNUM) (const_int 0))
		      (label_ref (match_operand 0 "" ""))
		      (pc)))]
  "TARGET_VFPU"
{
  if (!final_sequence && get_attr_length (insn) <= 8)
    return "%(bvt\t0,%0%#%)";
  return mips_output_conditional_branch (insn, operands,
					 MIPS_BRANCH ("bvt", "0,%0"),
					 MIPS_BRANCH ("bvf", "0,%0"));
}
  [(set_attr "type" "branch")])

(define_insn "*vfpu_branch_inverted"
  [(set (pc)
	(if_then_else (eq (reg:CCVF VFPU_CC_REGNUM) (const_int 0))
		      (label_ref (match_operand 0 "" ""))
		      (pc)))]
  "TARGET_VFPU"
{
  if (!final_sequence && get_attr_length (insn) <= 8)
    return "%(bvf\t0,%0%#%)";
  return mips_output_conditional_branch (insn, operands,
					 MIPS_BRANCH ("bvf", "0,%0"),
					 MIPS_BRANCH ("bvt", "0,%0"));
}
  [(set_attr "type" "branch")])

(define_insn "vcond_mask_<mode><vfmask>"
  [(set (match_operand:VFCOND 0 "register_operand" "=Yv,Yv")
	(unspec:VFCOND [(match_operand:VFCOND 1 "register_operand" "Yv,0")
			(match_operand:VFCOND 2 "register_operand" "0,Yv")
			(match_operand:<VFMASK> 3 "register_operand" "Ym,Ym")]
		       UNSPEC_VFPU_CMOV))]
  "TARGET_VFPU"
  "@
   vcmovt.<vsz>\t%0,%1,6
   vcmovf.<vsz>\t%0,%2,6"
  [(set_attr "type" "vfpu_arith")])

;; The comparison of a conditional move is in a pseudo, which can go out of the
;; way of the masks.
(define_expand "movccvf"
  [(set (match_operand:CCVF 0 "nonimmediate_operand")
	(match_operand:CCVF 1 "nonimmediate_operand"))]
  "TARGET_VFPU"
{
  if (!register_operand (operands[0], CCVFmode))
    operands[1] = force_reg (CCVFmode, operands[1]);
})

(define_insn "*movccvf_vfpu"
  [(set (match_operand:CCVF 0 "nonimmediate_operand" "=Ym,d,d,d,m")
	(match_operand:CCVF 1 "nonimmediate_operand" "d,Ym,d,m,d"))]
  "TARGET_VFPU
   && (register_operand (operands[0], CCVFmode)
       || register_operand (operands[1], CCVFmode))"
  "@
   mtvc\t%1,$131
   mfvc\t%0,$131
   move\t%0,%1
   lw\t%0,%1
   sw\t%1,%0"
  [(set_attr "move_type" "mtc,mfc,move,load,store")
   (set_attr "vfpu_time" "to,from,no,no,no")
   (set_attr "insn_count" "1,1,1,*,*")])

;; One comparison for the whole value.  The if-conversion makes these from the
;; branches above, and keeps the comparison if there is a cbranchcc4.
(define_expand "cbranchcc4"
  [(set (pc)
	(if_then_else (match_operator 0 "equality_operator"
		       [(match_operand 1 "register_operand")
			(match_operand 2 "const_0_operand")])
		      (label_ref (match_operand 3 ""))
		      (pc)))]
  "TARGET_VFPU")

(define_insn "*vfpu_cmov<mode>"
  [(set (match_operand:VF4 0 "register_operand" "=Yv,Yv")
	(if_then_else:VF4
	  (match_operator 3 "equality_operator"
	    [(match_operand:CCVF 4 "register_operand" "Ym,Ym") (const_int 0)])
	  (match_operand:VF4 1 "reg_or_0_operand" "Yv,0")
	  (match_operand:VF4 2 "reg_or_0_operand" "0,Yv")))]
  "TARGET_VFPU"
{
  bool on = (GET_CODE (operands[3]) == NE) == (which_alternative == 0);
  operands[1] = operands[1 + which_alternative];
  return on ? "vcmovt.q\t%0,%1,0" : "vcmovf.q\t%0,%1,0";
}
  [(set_attr "vfpu_time" "arith")
   (set_attr "type" "vfpu_arith")])

(define_expand "mov<mode>cc"
  [(set (match_operand:VF4 0 "register_operand")
	(if_then_else:VF4 (match_operand 1 "comparison_operator")
			  (match_operand:VF4 2 "reg_or_0_operand")
			  (match_operand:VF4 3 "reg_or_0_operand")))]
  "TARGET_VFPU"
{
  if (!mips_vfpu_expand_cmov (operands))
    FAIL;
  DONE;
})

;; A number of the FPU has a branch over a copy.
(define_insn "*vfpu_cmovsf"
  [(set (match_operand:SF 0 "register_operand" "=Yv,Yv,?f,?f")
	(if_then_else:SF
	  (match_operator 3 "equality_operator"
	    [(match_operand:CCVF 4 "register_operand" "Ym,Ym,Ym,Ym")
	     (const_int 0)])
	  (match_operand:SF 1 "reg_or_0_operand" "Yv,0,f,0")
	  (match_operand:SF 2 "reg_or_0_operand" "0,Yv,0,f")))]
  "TARGET_VFPU"
{
  bool on = (GET_CODE (operands[3]) == NE) == (which_alternative % 2 == 0);
  operands[1] = operands[1 + which_alternative % 2];
  if (which_alternative < 2)
    return on ? "vcmovt.s\t%0,%1,0" : "vcmovf.s\t%0,%1,0";
  return (on ? "%(bvtl\t0,1f\;mov.s\t%0,%1\n1:%)"
	  : "%(bvfl\t0,1f\;mov.s\t%0,%1\n1:%)");
}
  [(set_attr "vfpu_time" "arith,arith,no,no")
   (set_attr "type" "vfpu_arith,vfpu_arith,condmove,condmove")
   (set_attr "insn_count" "1,1,2,2")])

(define_insn "<vfpu_optab><mode>3"
  [(set (match_operand:VFMASK 0 "register_operand" "=d")
	(vfpu_logic:VFMASK (match_operand:VFMASK 1 "register_operand" "%d")
			   (match_operand:VFMASK 2 "register_operand" "d")))]
  "TARGET_VFPU"
  "<vfpu_insn>\t%0,%1,%2"
  [(set_attr "alu_type" "<vfpu_insn>")])

(define_insn "one_cmpl<mode>2"
  [(set (match_operand:VFMASK 0 "register_operand" "=d")
	(not:VFMASK (match_operand:VFMASK 1 "register_operand" "d")))]
  "TARGET_VFPU"
  "xori\t%0,%1,<vfall>"
  [(set_attr "alu_type" "xor")])

;; ---------------------------------------------------------------------
;; Matrices.  A matrix is four columns; TRANSPOSED operands only exist as
;; operands of these instructions.
;; ---------------------------------------------------------------------

(define_insn "vfpu_vmtrans_q"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(vec_select:V16SF
	  (match_operand:V16SF 1 "register_operand" "Yv")
	  (match_operand 2 "vfpu_transpose_operand" "")))]
  "TARGET_VFPU"
  "vmmov.q\t%0,%e1"
  [(set_attr "vfpu_time" "copy4")
   (set_attr "type" "vfpu_tfm")])

(define_int_iterator VFPU_MMUL [UNSPEC_VFPU_MMUL UNSPEC_VFPU_MMUL3])
(define_int_attr mmulsz [(UNSPEC_VFPU_MMUL "q") (UNSPEC_VFPU_MMUL3 "t")])
(define_int_attr mmultime [(UNSPEC_VFPU_MMUL "long16")
			   (UNSPEC_VFPU_MMUL3 "long9")])

(define_insn "vfpu_vmmul_<mmulsz>"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(unspec:V16SF [(match_operand:V16SF 1 "register_operand" "Yv")
		       (match_operand:V16SF 2 "register_operand" "Yv")]
		      VFPU_MMUL))]
  "TARGET_VFPU"
  "vmmul.<mmulsz>\t%0,%1,%2"
  [(set_attr "vfpu_time" "<mmultime>")
   (set_attr "type" "vfpu_mmul")])

(define_insn "*vfpu_vmmul_<mmulsz>_t1"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(unspec:V16SF [(vec_select:V16SF
			 (match_operand:V16SF 1 "register_operand" "Yv")
			 (match_operand 3 "vfpu_transpose_operand" ""))
		       (match_operand:V16SF 2 "register_operand" "Yv")]
		      VFPU_MMUL))]
  "TARGET_VFPU"
  "vmmul.<mmulsz>\t%0,%e1,%2"
  [(set_attr "vfpu_time" "<mmultime>")
   (set_attr "type" "vfpu_mmul")])

(define_insn "*vfpu_vmmul_<mmulsz>_t2"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(unspec:V16SF [(match_operand:V16SF 1 "register_operand" "Yv")
		       (vec_select:V16SF
			 (match_operand:V16SF 2 "register_operand" "Yv")
			 (match_operand 3 "vfpu_transpose_operand" ""))]
		      VFPU_MMUL))]
  "TARGET_VFPU"
  "vmmul.<mmulsz>\t%0,%1,%e2"
  [(set_attr "vfpu_time" "<mmultime>")
   (set_attr "type" "vfpu_mmul")])

(define_insn "*vfpu_vmmul_<mmulsz>_t12"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(unspec:V16SF [(vec_select:V16SF
			 (match_operand:V16SF 1 "register_operand" "Yv")
			 (match_operand 3 "vfpu_transpose_operand" ""))
		       (vec_select:V16SF
			 (match_operand:V16SF 2 "register_operand" "Yv")
			 (match_operand 4 "vfpu_transpose_operand" ""))]
		      VFPU_MMUL))]
  "TARGET_VFPU"
  "vmmul.<mmulsz>\t%0,%e1,%e2"
  [(set_attr "vfpu_time" "<mmultime>")
   (set_attr "type" "vfpu_mmul")])

;; The instruction multiplies the columns of its matrix operand by the
;; vector.  The built-in functions multiply the rows, as mathematics do, so
;; they give it the transposed matrix.
(define_int_iterator VFPU_TFM [UNSPEC_VFPU_TFM4 UNSPEC_VFPU_HTFM4
			       UNSPEC_VFPU_TFM3 UNSPEC_VFPU_HTFM3])
(define_int_attr tfm [(UNSPEC_VFPU_TFM4 "vtfm4_q") (UNSPEC_VFPU_HTFM4 "vhtfm4_q")
		      (UNSPEC_VFPU_TFM3 "vtfm3_t")
		      (UNSPEC_VFPU_HTFM3 "vhtfm3_t")])
(define_int_attr tfminsn [(UNSPEC_VFPU_TFM4 "vtfm4.q")
			  (UNSPEC_VFPU_HTFM4 "vhtfm4.q")
			  (UNSPEC_VFPU_TFM3 "vtfm3.t")
			  (UNSPEC_VFPU_HTFM3 "vhtfm3.t")])

(define_int_attr tfmtime [(UNSPEC_VFPU_TFM4 "long4")
			  (UNSPEC_VFPU_HTFM4 "long4")
			  (UNSPEC_VFPU_TFM3 "long3")
			  (UNSPEC_VFPU_HTFM3 "long3")])

(define_insn "vfpu_<tfm>"
  [(set (match_operand:V4SF 0 "register_operand" "=&Yv")
	(unspec:V4SF [(match_operand:V16SF 1 "register_operand" "Yv")
		      (match_operand:V4SF 2 "register_operand" "Yv")]
		     VFPU_TFM))]
  "TARGET_VFPU"
  "<tfminsn>\t%0,%e1,%2"
  [(set_attr "vfpu_time" "<tfmtime>")
   (set_attr "type" "vfpu_tfm")
   (set_attr "vfpu_row" "apart")])

(define_insn "*vfpu_<tfm>_transposed"
  [(set (match_operand:V4SF 0 "register_operand" "=&Yv")
	(unspec:V4SF [(vec_select:V16SF
			(match_operand:V16SF 1 "register_operand" "Yv")
			(match_operand 3 "vfpu_transpose_operand" ""))
		      (match_operand:V4SF 2 "register_operand" "Yv")]
		     VFPU_TFM))]
  "TARGET_VFPU"
  "<tfminsn>\t%0,%1,%2"
  [(set_attr "vfpu_time" "<tfmtime>")
   (set_attr "type" "vfpu_tfm")
   (set_attr "vfpu_row" "apart")])

(define_expand "vfpu_vmscl_q"
  [(set (match_operand:V16SF 0 "register_operand")
	(mult:V16SF (vec_duplicate:V16SF (match_operand:SF 2 "register_operand"))
		    (match_operand:V16SF 1 "register_operand")))]
  "TARGET_VFPU")

(define_insn "*vfpu_vmscl_q"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv,&Yv")
	(mult:V16SF (vec_duplicate:V16SF
		      (match_operand:SF 2 "register_operand" "Yv,Yv"))
		    (match_operand:V16SF 1 "register_operand" "Yv,0")))]
  "TARGET_VFPU"
  "vmscl.q\t%0,%1,%2"
  [(set_attr "vfpu_time" "scale4")
   (set_attr "type" "vfpu_tfm")])

;; Columns and rows.
(define_expand "vfpu_mgetc_q"
  [(match_operand:V4SF 0 "register_operand")
   (match_operand:V16SF 1 "register_operand")
   (match_operand:SI 2 "const_0_to_3_operand")]
  "TARGET_VFPU"
{
  emit_move_insn (operands[0],
		  simplify_gen_subreg (V4SFmode, operands[1], V16SFmode,
				       16 * INTVAL (operands[2])));
  DONE;
})

(define_expand "vfpu_msetc_q"
  [(match_operand:V16SF 0 "register_operand")
   (match_operand:V16SF 1 "register_operand")
   (match_operand:V4SF 2 "register_operand")
   (match_operand:SI 3 "const_0_to_3_operand")]
  "TARGET_VFPU"
{
  rtx x = gen_reg_rtx (V16SFmode);
  emit_move_insn (x, operands[1]);
  emit_move_insn (simplify_gen_subreg (V4SFmode, x, V16SFmode,
				       16 * INTVAL (operands[3])),
		  operands[2]);
  emit_move_insn (operands[0], x);
  DONE;
})

(define_expand "vfpu_mset_q"
  [(match_operand:V16SF 0 "register_operand")
   (match_operand:V4SF 1 "register_operand")
   (match_operand:V4SF 2 "register_operand")
   (match_operand:V4SF 3 "register_operand")
   (match_operand:V4SF 4 "register_operand")]
  "TARGET_VFPU"
{
  rtx x = gen_reg_rtx (V16SFmode);
  emit_clobber (x);
  for (int i = 0; i < 4; i++)
    emit_move_insn (simplify_gen_subreg (V4SFmode, x, V16SFmode, 16 * i),
		    operands[i + 1]);
  emit_move_insn (operands[0], x);
  DONE;
})

(define_insn "vfpu_mgetr_q"
  [(set (match_operand:V4SF 0 "nonimmediate_operand" "=Yv,m")
	(unspec:V4SF [(match_operand:V16SF 1 "register_operand" "Yv,Yv")
		      (match_operand:SI 2 "const_0_to_3_operand" "")]
		     UNSPEC_VFPU_GETROW))]
  "TARGET_VFPU"
  "@
   vmov.q\t%0,%r1%2
   sv.q\t%r1%2,%0"
  [(set_attr "move_type" "fmove,fpstore")
   (set_attr "vfpu_time" "move,store")
   (set_attr "insn_count" "1,1")])

(define_insn "vfpu_msetr_q"
  [(set (match_operand:V16SF 0 "register_operand" "=Yv,Yv,Yv")
	(unspec:V16SF [(match_operand:V16SF 1 "register_operand" "0,0,0")
		       (match_operand:V4SF 2 "vfpu_row_source_operand"
			"Yv,m,YG")
		       (match_operand:SI 3 "const_0_to_3_operand" "")]
		      UNSPEC_VFPU_SETROW))]
  "TARGET_VFPU"
  "@
   vmov.q\t%r0%3,%2
   lv.q\t%r0%3,%2
   vzero.q\t%r0%3"
  [(set_attr "move_type" "fmove,fpload,fmove")
   (set_attr "vfpu_time" "move,load,move")
   (set_attr "insn_count" "1,1,1")])

;; Instructions that read or write rows of matrices.  The allocator gives
;; registers to whole matrices, and here an operand of mode V16SF, where the
;; instruction wants a V4SF, stands for a row of the matrix.  Only
;; mips-vfpu-rows.cc makes these.
;;
;; The operands are those of another instruction, the registers first, then two
;; constants (0 if it has less), the code of that instruction, which gives the
;; template, and the numbers of the rows, two bits for each operand from
;; operand 0.

;; The model of a copy.
(define_insn "vfpu_vmov_q"
  [(set (match_operand:V4SF 0 "register_operand" "=Yv")
	(unspec:V4SF [(match_operand:V4SF 1 "register_operand" "Yv")]
		     UNSPEC_VFPU_MOVE))]
  "TARGET_VFPU"
  "vmov.q\t%0,%1"
  [(set_attr "type" "vfpu_move")
   (set_attr "vfpu_row" "any")])

(define_mode_iterator VFROUT [SF V4SF SI V2SI V4SI V4BI])
(define_mode_iterator VFRIN1 [V4SF V16SF])
(define_mode_iterator VFRIN2 [SF V4SF V16SF])
(define_mode_iterator VFRIN [SF V4SF SI V2SF V2SI V4SI V16SF])
(define_mode_attr vfrout [(SF "=Yv") (V4SF "=Yv") (SI "=Yv") (V2SI "=Yv")
			  (V4SI "=Yv") (V4BI "=Ym")])
(define_mode_attr vfrapart [(SF "=&Yv") (V4SF "=&Yv") (SI "=&Yv")
			    (V2SI "=&Yv") (V4SI "=&Yv") (V4BI "=&Ym")])

(define_insn "*vfpu_rows1_<VFROUT:mode>"
  [(set (match_operand:VFROUT 0 "register_operand" "<VFROUT:vfrout>")
	(unspec:VFROUT [(match_operand:V16SF 1 "register_operand" "Yv")
			(match_operand 2 "" "")
			(match_operand 3 "" "")
			(match_operand 4 "const_int_operand" "")
			(match_operand 5 "const_int_operand" "")]
		       UNSPEC_VFPU_ROWS))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 1, false, insn); }
  [(set_attr "type" "vfpu_arith")
   (set (attr "insn_count")
	(symbol_ref "mips_vfpu_rows_count (operands[2])"))])

(define_insn "*vfpu_rows1_apart_<VFROUT:mode>"
  [(set (match_operand:VFROUT 0 "register_operand" "<VFROUT:vfrapart>")
	(unspec:VFROUT [(match_operand:V16SF 1 "register_operand" "Yv")
			(match_operand 2 "" "")
			(match_operand 3 "" "")
			(match_operand 4 "const_int_operand" "")
			(match_operand 5 "const_int_operand" "")]
		       UNSPEC_VFPU_ROWS_APART))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 1, false, insn); }
  [(set_attr "type" "vfpu_func")
   (set (attr "insn_count")
	(symbol_ref "mips_vfpu_rows_count (operands[2])"))])

(define_insn "*vfpu_rows2_<VFROUT:mode>_<VFRIN2:mode><VFRIN1:mode>"
  [(set (match_operand:VFROUT 0 "register_operand" "<VFROUT:vfrout>")
	(unspec:VFROUT [(match_operand:VFRIN2 1 "register_operand" "Yv")
			(match_operand:VFRIN1 2 "register_operand" "Yv")
			(match_operand 3 "" "")
			(match_operand 4 "" "")
			(match_operand 5 "const_int_operand" "")
			(match_operand 6 "const_int_operand" "")]
		       UNSPEC_VFPU_ROWS))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 2, false, insn); }
  [(set_attr "type" "vfpu_arith")])

;; vscl.
(define_insn "*vfpu_rows2_scale"
  [(set (match_operand:V4SF 0 "register_operand" "=Yv")
	(unspec:V4SF [(match_operand:V16SF 1 "register_operand" "Yv")
		      (match_operand:SF 2 "register_operand" "Yv")
		      (match_operand 3 "" "")
		      (match_operand 4 "" "")
		      (match_operand 5 "const_int_operand" "")
		      (match_operand 6 "const_int_operand" "")]
		     UNSPEC_VFPU_ROWS))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 2, false, insn); }
  [(set_attr "type" "vfpu_arith")])

(define_insn "*vfpu_rows2_apart_<VFRIN2:mode><VFRIN1:mode>"
  [(set (match_operand:V4SF 0 "register_operand" "=&Yv")
	(unspec:V4SF [(match_operand:VFRIN2 1 "register_operand" "Yv")
		      (match_operand:VFRIN1 2 "register_operand" "Yv")
		      (match_operand 3 "" "")
		      (match_operand 4 "" "")
		      (match_operand 5 "const_int_operand" "")
		      (match_operand 6 "const_int_operand" "")]
		     UNSPEC_VFPU_ROWS_APART))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 2, false, insn); }
  [(set_attr "type" "vfpu_tfm")])

;; The same, when the result is a row of operand 0, which keeps its other rows.
(define_insn "*vfpu_setrows1_<mode>"
  [(set (match_operand:V16SF 0 "register_operand" "=Yv")
	(unspec:V16SF [(match_operand:VFRIN 1 "register_operand" "Yv")
		       (match_operand 2 "" "")
		       (match_operand 3 "" "")
		       (match_operand 4 "const_int_operand" "")
		       (match_operand 5 "const_int_operand" "")
		       (match_operand:V16SF 6 "register_operand" "0")]
		      UNSPEC_VFPU_ROWS))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 1, true, insn); }
  [(set_attr "type" "vfpu_arith")
   (set (attr "insn_count")
	(symbol_ref "mips_vfpu_rows_count (operands[2])"))])

(define_insn "*vfpu_setrows1_apart_<mode>"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(unspec:V16SF [(match_operand:VFRIN 1 "register_operand" "Yv")
		       (match_operand 2 "" "")
		       (match_operand 3 "" "")
		       (match_operand 4 "const_int_operand" "")
		       (match_operand 5 "const_int_operand" "")
		       (match_operand:V16SF 6 "register_operand" "0")]
		      UNSPEC_VFPU_ROWS_APART))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 1, true, insn); }
  [(set_attr "type" "vfpu_func")
   (set (attr "insn_count")
	(symbol_ref "mips_vfpu_rows_count (operands[2])"))])

(define_mode_iterator VFRIN2B [SF V4SF V16SF])
(define_insn "*vfpu_setrows2_<VFRIN2:mode><VFRIN2B:mode>"
  [(set (match_operand:V16SF 0 "register_operand" "=Yv")
	(unspec:V16SF [(match_operand:VFRIN2 1 "register_operand" "Yv")
		       (match_operand:VFRIN2B 2 "register_operand" "Yv")
		       (match_operand 3 "" "")
		       (match_operand 4 "" "")
		       (match_operand 5 "const_int_operand" "")
		       (match_operand 6 "const_int_operand" "")
		       (match_operand:V16SF 7 "register_operand" "0")]
		      UNSPEC_VFPU_ROWS))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 2, true, insn); }
  [(set_attr "type" "vfpu_arith")])

(define_insn "*vfpu_setrows2_apart_<VFRIN1:mode><VFRIN2:mode>"
  [(set (match_operand:V16SF 0 "register_operand" "=&Yv")
	(unspec:V16SF [(match_operand:VFRIN1 1 "register_operand" "Yv")
		       (match_operand:VFRIN2 2 "register_operand" "Yv")
		       (match_operand 3 "" "")
		       (match_operand 4 "" "")
		       (match_operand 5 "const_int_operand" "")
		       (match_operand 6 "const_int_operand" "")
		       (match_operand:V16SF 7 "register_operand" "0")]
		      UNSPEC_VFPU_ROWS_APART))]
  "TARGET_VFPU"
  { return mips_vfpu_output_rows (operands, 2, true, insn); }
  [(set_attr "type" "vfpu_tfm")])

;; ---------------------------------------------------------------------
;; The other instructions, for the functions of mips-vfpu.def.  The first
;; constant is the number of the function, the second one the immediate
;; operand, if any.
;; ---------------------------------------------------------------------

(define_mode_attr VFSINT [(SF "SI") (V2SF "V2SI") (V4SF "V4SI")])
(define_mode_iterator VFOUT [SF V2SF V4SF SI V2SI V4SI])
(define_mode_iterator VFIN [SF V2SF V4SF SI V2SI V4SI])

;; The result can be in the registers of the operands, or in some of them: the
;; VFPU reads all the operands before it writes, except in the instructions
;; that it repeats for each lane.
(define_insn "*vfpu_lanes0_<mode>"
  [(set (match_operand:VFSV 0 "register_operand" "=Yv")
	(unspec:VFSV [(match_operand 1 "const_int_operand" "")
	   (match_operand 2 "const_int_operand" "")]
	  UNSPEC_VFPU_LANES))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[1]), INTVAL (operands[2]),
			      0);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[1])))"))
   (set_attr "type" "vfpu_func")])

(define_insn "*vfpu_lanes1_<VFOUT:mode><VFIN:mode>"
  [(set (match_operand:VFOUT 0 "register_operand" "=Yv")
	(unspec:VFOUT [(match_operand:VFIN 1 "register_operand" "Yv")
	   (match_operand 2 "const_int_operand" "")
	   (match_operand 3 "const_int_operand" "")]
	  UNSPEC_VFPU_LANES))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[2]), INTVAL (operands[3]),
			      1);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[2])))"))
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "any")])

(define_insn "*vfpu_lanes2_<mode>"
  [(set (match_operand:VFSV 0 "register_operand" "=Yv")
	(unspec:VFSV [(match_operand:VFSV 1 "register_operand" "Yv")
	   (match_operand:VFSV 2 "register_operand" "Yv")
	   (match_operand 3 "const_int_operand" "")
	   (match_operand 4 "const_int_operand" "")]
	  UNSPEC_VFPU_LANES))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[3]), INTVAL (operands[4]),
			      2);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[3])))"))
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "any")])

(define_insn "*vfpu_scale3"
  [(set (match_operand:V4SF 0 "register_operand" "=Yv")
	(unspec:V4SF [(match_operand:V4SF 1 "register_operand" "Yv")
	   (match_operand:SF 2 "register_operand" "Yv")
	   (match_operand 3 "const_int_operand" "")
	   (match_operand 4 "const_int_operand" "")]
	  UNSPEC_VFPU_LANES))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[3]), INTVAL (operands[4]),
			      2);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[3])))"))
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "any")])

(define_insn "*vfpu_sbn"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:SF 1 "register_operand" "Yv")
	   (match_operand:SI 2 "register_operand" "Yv")
	   (match_operand 3 "const_int_operand" "")
	   (match_operand 4 "const_int_operand" "")]
	  UNSPEC_VFPU_LANES))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[3]), INTVAL (operands[4]),
			      2);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[3])))"))
   (set_attr "type" "vfpu_func")])

(define_insn "*vfpu_dot_<mode>"
  [(set (match_operand:SF 0 "register_operand" "=Yv")
	(unspec:SF [(match_operand:VFV 1 "register_operand" "Yv")
	   (match_operand:VFV 2 "register_operand" "Yv")
	   (match_operand 3 "const_int_operand" "")
	   (match_operand 4 "const_int_operand" "")]
	  UNSPEC_VFPU_LANES))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[3]), INTVAL (operands[4]),
			      2);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[3])))"))
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "any")])

;; An instruction that is repeated, or that may be: the result must be apart from
;; the operand.
(define_insn "*vfpu_apart1_<VFOUT:mode><VFIN:mode>"
  [(set (match_operand:VFOUT 0 "register_operand" "=&Yv")
	(unspec:VFOUT [(match_operand:VFIN 1 "register_operand" "Yv")
	   (match_operand 2 "const_int_operand" "")
	   (match_operand 3 "const_int_operand" "")]
	  UNSPEC_VFPU_APART))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[2]), INTVAL (operands[3]),
			      1);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[2])))"))
   (set_attr "type" "vfpu_func")
   (set_attr "vfpu_row" "apart")])

;; The generator of random numbers has a state.
(define_insn "*vfpu_random_<mode>"
  [(set (match_operand:VFSV 0 "register_operand" "=Yv")
	(unspec_volatile:VFSV [(match_operand 1 "const_int_operand" "")
	   (match_operand 2 "const_int_operand" "")]
	  UNSPEC_VFPU_RANDOM))]
  "TARGET_VFPU"
{
  return mips_vfpu_output_op (INTVAL (operands[1]), INTVAL (operands[2]),
			      0);
}
  [(set (attr "vfpu_time")
	(symbol_ref "((enum attr_vfpu_time) mips_vfpu_op_time (INTVAL (operands[1])))"))
   (set_attr "type" "vfpu_func")])

(define_insn "vfpu_seed"
  [(unspec_volatile [(match_operand:SI 0 "register_operand" "Yv")]
		    UNSPEC_VFPU_SEED)]
  "TARGET_VFPU"
  "vrnds.s\t%0"
  [(set_attr "vfpu_time" "arith")
   (set_attr "type" "vfpu_func")])

;; All the bits of VFPU_CC that a comparison writes, as an integer.
(define_insn "*vfpu_cmpcc_<mode>"
  [(set (match_operand:SI 0 "register_operand" "=d")
	(unspec:SI [(match_operand:VFSV 1 "register_operand" "Yv")
		    (match_operand:VFSV 2 "register_operand" "Yv")
		    (match_operand 3 "const_int_operand" "")
		    (match_operand 4 "const_int_operand" "")]
		   UNSPEC_VFPU_CMPCC))
   (clobber (reg:CCVF VFPU_CC_REGNUM))]
  "TARGET_VFPU"
{
  output_asm_insn (mips_vfpu_output_cmp (mips_vfpu_op_size
					 (INTVAL (operands[3])),
					 INTVAL (operands[4])), operands);
  return "vnop\;mfvc\t%0,$131";
}
  [(set_attr "vfpu_time" "from2")
   (set_attr "type" "vfpu_move")
   (set_attr "insn_count" "3")])

(define_insn "vfpu_read_control"
  [(set (match_operand:SI 0 "register_operand" "=d")
	(unspec_volatile:SI [(match_operand 1 "const_uimm4_operand" "")]
			    UNSPEC_VFPU_MFVC))]
  "TARGET_VFPU"
{
  operands[1] = GEN_INT (128 + INTVAL (operands[1]));
  return "vnop\;mfvc\t%0,$%1";
}
  [(set_attr "vfpu_time" "from")
   (set_attr "type" "mfc")
   (set_attr "insn_count" "2")])

(define_insn "vfpu_write_control"
  [(unspec_volatile [(match_operand:SI 0 "reg_or_0_operand" "dJ")
		     (match_operand 1 "const_uimm4_operand" "")]
		    UNSPEC_VFPU_MTVC)
   (clobber (reg:CCVF VFPU_CC_REGNUM))]
  "TARGET_VFPU"
{
  operands[1] = GEN_INT (128 + INTVAL (operands[1]));
  return "mtvc\t%z0,$%1";
}
  [(set_attr "vfpu_time" "to")
   (set_attr "type" "mtc")])
