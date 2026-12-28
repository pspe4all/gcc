;; DFA-based pipeline description for the Allegrex.
;; Copyright (C) 2026 hlide
;;
;; This file is part of GCC.

;; GCC is free software; you can redistribute it and/or modify it
;; under the terms of the GNU General Public License as published
;; by the Free Software Foundation; either version 3, or (at your
;; option) any later version.

;; GCC is distributed in the hope that it will be useful, but WITHOUT
;; ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
;; or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public
;; License for more details.

;; You should have received a copy of the GNU General Public License
;; along with GCC; see the file COPYING3.  If not see
;; <http://www.gnu.org/licenses/>.

;; The latencies were measured on a PSP.  The processor starts one instruction
;; per cycle, in order.

;; The multiplier and the divider work beside the pipeline, which waits only
;; for an instruction that needs HI or LO before the end.  Only madd and its
;; kind keep the multiplier from the next one.  A division takes from 18 to 34
;; cycles, more for large numbers.

(define_insn_reservation "allegrex_imul" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "imul"))
  "alu")

(define_insn_reservation "allegrex_imadd" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "imul3,imadd"))
  "alu+imuldiv,imuldiv*3")

(define_insn_reservation "allegrex_idiv" 34
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "idiv"))
  "alu")

(define_insn_reservation "allegrex_hilo" 1
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "mfhi,mflo,mthi,mtlo"))
  "alu")

;; ---------------------------------------------------------------------
;; The VFPU.  An instruction starts only if its result comes after those of the
;; instructions before it.  The stages say how far these are from their end:
;; an instruction with a latency of 7 goes through the stages 1 to 7, one with
;; a latency of 5 enters at the third one, and so on.  The longer ones are a
;; series of parts, that keep the unit, and give one number or one column each.
;; ---------------------------------------------------------------------

(define_automaton "allegrex_vfpu,allegrex_fdiv,allegrex_mem")
(define_cpu_unit "vfpu,allegrex_enter3,allegrex_enter5" "allegrex_vfpu")
(define_cpu_unit "allegrex_stage2,allegrex_stage3,allegrex_stage4,
		  allegrex_stage5" "allegrex_vfpu")
(absence_set "allegrex_enter5" "allegrex_stage2,allegrex_stage3")
(absence_set "allegrex_enter3" "allegrex_stage2,allegrex_stage3,
				allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_move" 3
  (eq_attr "vfpu_time" "move")
  "alu+vfpu+allegrex_enter3")

;; The flags do not wait for the results before them, nor vcmovt for the flags.
(define_insn_reservation "allegrex_vfpu_cmp" 1
  (eq_attr "vfpu_time" "cmp")
  "alu+vfpu")

(define_insn_reservation "allegrex_vfpu_arith" 5
  (eq_attr "vfpu_time" "arith")
  "alu+vfpu+allegrex_enter5,allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_arith4" 8
  (eq_attr "vfpu_time" "arith4")
  "(alu+vfpu)*4")

(define_insn_reservation "allegrex_vfpu_dot" 7
  (eq_attr "vfpu_time" "dot")
  "alu+vfpu,allegrex_stage2,allegrex_stage3,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_long2" 8
  (eq_attr "vfpu_time" "long2")
  "alu+vfpu,vfpu,allegrex_stage2,allegrex_stage3,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_long3" 9
  (eq_attr "vfpu_time" "long3")
  "alu+vfpu,vfpu*2,allegrex_stage2,allegrex_stage3,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_long4" 10
  (eq_attr "vfpu_time" "long4")
  "alu+vfpu,vfpu*3,allegrex_stage2,allegrex_stage3,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_long9" 15
  (eq_attr "vfpu_time" "long9")
  "alu+vfpu,vfpu*8,allegrex_stage2,allegrex_stage3,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_long16" 22
  (eq_attr "vfpu_time" "long16")
  "alu+vfpu,vfpu*15,allegrex_stage2,allegrex_stage3,\
   allegrex_stage4,allegrex_stage5")

;; vmscl
(define_insn_reservation "allegrex_vfpu_scale2" 6
  (eq_attr "vfpu_time" "scale2")
  "alu+vfpu+allegrex_enter5,vfpu,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_scale3" 7
  (eq_attr "vfpu_time" "scale3")
  "alu+vfpu+allegrex_enter5,vfpu*2,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_scale4" 8
  (eq_attr "vfpu_time" "scale4")
  "alu+vfpu+allegrex_enter5,vfpu*3,\
   allegrex_stage4,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_copy2" 4
  (eq_attr "vfpu_time" "copy2")
  "alu+vfpu+allegrex_enter3,vfpu")

(define_insn_reservation "allegrex_vfpu_copy3" 5
  (eq_attr "vfpu_time" "copy3")
  "alu+vfpu+allegrex_enter3,vfpu*2")

(define_insn_reservation "allegrex_vfpu_copy4" 6
  (eq_attr "vfpu_time" "copy4")
  "alu+vfpu+allegrex_enter3,vfpu*3")

(define_insn_reservation "allegrex_vfpu_div1" 17
  (eq_attr "vfpu_time" "div1")
  "alu+vfpu+allegrex_enter5,vfpu*13,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_div2" 31
  (eq_attr "vfpu_time" "div2")
  "alu+vfpu+allegrex_enter5,vfpu*27,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_div3" 45
  (eq_attr "vfpu_time" "div3")
  "alu+vfpu+allegrex_enter5,vfpu*41,allegrex_stage5")

(define_insn_reservation "allegrex_vfpu_div4" 59
  (eq_attr "vfpu_time" "div4")
  "alu+vfpu+allegrex_enter5,vfpu*55,allegrex_stage5")

;; vrndi, vrndf1 and vrndf2
(define_insn_reservation "allegrex_vfpu_random1" 5
  (eq_attr "vfpu_time" "random1")
  "alu+vfpu+allegrex_enter3,vfpu*2")

(define_insn_reservation "allegrex_vfpu_random2" 8
  (eq_attr "vfpu_time" "random2")
  "alu+vfpu+allegrex_enter3,vfpu*5")

(define_insn_reservation "allegrex_vfpu_random3" 11
  (eq_attr "vfpu_time" "random3")
  "alu+vfpu+allegrex_enter3,vfpu*8")

(define_insn_reservation "allegrex_vfpu_random4" 14
  (eq_attr "vfpu_time" "random4")
  "alu+vfpu+allegrex_enter3,vfpu*11")

;; sv holds the processor for five cycles and mfv for six.  The next load or
;; store after sv waits for two more, and so does the first instruction that
;; reads the result of mfv.
(define_insn_reservation "allegrex_vfpu_to" 3
  (eq_attr "vfpu_time" "to")
  "alu+vfpu+allegrex_enter3")

(define_insn_reservation "allegrex_vfpu_load" 3
  (eq_attr "vfpu_time" "load")
  "alu+vfpu+allegrex_enter3+allegrex_mem")

(define_insn_reservation "allegrex_vfpu_load4" 6
  (eq_attr "vfpu_time" "load4")
  "(alu+vfpu+allegrex_enter3+allegrex_mem)*4")

(define_insn_reservation "allegrex_vfpu_from" 8
  (eq_attr "vfpu_time" "from")
  "alu*6")

(define_insn_reservation "allegrex_vfpu_from2" 14
  (eq_attr "vfpu_time" "from2")
  "alu*12")

(define_insn_reservation "allegrex_vfpu_store" 7
  (eq_attr "vfpu_time" "store")
  "(alu+allegrex_mem)*5,allegrex_mem*2")

(define_insn_reservation "allegrex_vfpu_store2" 14
  (eq_attr "vfpu_time" "store2")
  "(alu+allegrex_mem)*12,allegrex_mem*2")

(define_insn_reservation "allegrex_vfpu_store4" 28
  (eq_attr "vfpu_time" "store4")
  "(alu+allegrex_mem)*26,allegrex_mem*2")

;; ---------------------------------------------------------------------
;; The FPU and the memory.  A division or a square root keeps the whole FPU.
;; Two results in the same register of the FPU are five cycles apart: see
;; mips_adjust_cost.
;; ---------------------------------------------------------------------

(define_cpu_unit "allegrex_fdiv" "allegrex_fdiv")
(define_cpu_unit "allegrex_mem" "allegrex_mem")

(define_insn_reservation "allegrex_fpu" 5
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "fadd,fmul,fmove,fabs,fneg,fcvt"))
  "alu+allegrex_fdiv")

(define_insn_reservation "allegrex_fcmp" 1
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "fcmp"))
  "alu")

(define_insn_reservation "allegrex_fdiv" 31
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "fdiv"))
  "alu+allegrex_fdiv,allegrex_fdiv*29")

(define_insn_reservation "allegrex_fsqrt" 30
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "fsqrt"))
  "alu+allegrex_fdiv,allegrex_fdiv*28")

(define_insn_reservation "allegrex_xfer" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "mfc,mtc"))
  "alu")

(define_insn_reservation "allegrex_load" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "load,fpload"))
  "alu+allegrex_mem")

;; A load or a store just after a store waits.
(define_insn_reservation "allegrex_store" 1
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "store,fpstore"))
  "alu+allegrex_mem,allegrex_mem*2")

(define_insn_reservation "allegrex_branch" 1
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "branch"))
  "alu")

;; bvt and bvf come at least seven instructions after vcmp.
(define_bypass 8 "allegrex_vfpu_cmp" "allegrex_branch")
