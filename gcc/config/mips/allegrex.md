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
;; for an instruction that needs HI, LO or the unit before the end.
(define_insn_reservation "allegrex_imul" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "imul"))
  "imuldiv*3")

(define_insn_reservation "allegrex_imadd" 4
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "imul3,imadd"))
  "imuldiv*4")

(define_insn_reservation "allegrex_idiv" 36
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "idiv"))
  "imuldiv*36")

(define_insn_reservation "allegrex_hilo" 1
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "mfhi,mflo,mthi,mtlo"))
  "imuldiv")

;; ---------------------------------------------------------------------
;; The VFPU.  An instruction starts only if its result comes after those of the
;; instructions before it.  The stages say how far these are from their end:
;; an instruction with a latency of 7 goes through the stages 1 to 7, one with
;; a latency of 5 enters at the third one, and so on.  The longer ones keep the
;; unit, then are like the last of their parts.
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

(define_insn_reservation "allegrex_vfpu_cmp" 3
  (eq_attr "vfpu_time" "cmp")
  "alu+vfpu+allegrex_enter3")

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

(define_insn_reservation "allegrex_vfpu_copy2" 4
  (eq_attr "vfpu_time" "copy2")
  "alu+vfpu,vfpu+allegrex_enter3")

(define_insn_reservation "allegrex_vfpu_copy3" 5
  (eq_attr "vfpu_time" "copy3")
  "alu+vfpu,vfpu,vfpu+allegrex_enter3")

(define_insn_reservation "allegrex_vfpu_copy4" 6
  (eq_attr "vfpu_time" "copy4")
  "alu+vfpu,vfpu*2,vfpu+allegrex_enter3")

(define_insn_reservation "allegrex_vfpu_div1" 17
  (eq_attr "vfpu_time" "div1")
  "alu+vfpu,vfpu*13")

(define_insn_reservation "allegrex_vfpu_div2" 31
  (eq_attr "vfpu_time" "div2")
  "alu+vfpu,vfpu*27")

(define_insn_reservation "allegrex_vfpu_div3" 45
  (eq_attr "vfpu_time" "div3")
  "alu+vfpu,vfpu*41")

(define_insn_reservation "allegrex_vfpu_div4" 59
  (eq_attr "vfpu_time" "div4")
  "alu+vfpu,vfpu*55")

;; The processor waits for the end of mfv and sv.
(define_insn_reservation "allegrex_vfpu_load" 3
  (eq_attr "vfpu_time" "to,load")
  "alu+vfpu+allegrex_enter3")

(define_insn_reservation "allegrex_vfpu_load4" 6
  (eq_attr "vfpu_time" "load4")
  "(alu+vfpu+allegrex_enter3)*4")

(define_insn_reservation "allegrex_vfpu_from" 6
  (eq_attr "vfpu_time" "from")
  "alu*6")

(define_insn_reservation "allegrex_vfpu_from2" 12
  (eq_attr "vfpu_time" "from2")
  "alu*12")

(define_insn_reservation "allegrex_vfpu_store" 7
  (eq_attr "vfpu_time" "store")
  "alu*7")

(define_insn_reservation "allegrex_vfpu_store2" 14
  (eq_attr "vfpu_time" "store2")
  "alu*14")

(define_insn_reservation "allegrex_vfpu_store4" 28
  (eq_attr "vfpu_time" "store4")
  "alu*28")

;; ---------------------------------------------------------------------
;; The FPU and the memory
;; ---------------------------------------------------------------------

(define_cpu_unit "allegrex_fdiv" "allegrex_fdiv")
(define_cpu_unit "allegrex_mem" "allegrex_mem")

(define_insn_reservation "allegrex_fpu" 5
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "fadd,fmul,fmove,fabs,fneg,fcvt"))
  "alu")

(define_insn_reservation "allegrex_fcmp" 2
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

(define_insn_reservation "allegrex_mfc" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "mfc"))
  "alu")

;; The FPU takes one more cycle to receive a number.
(define_insn_reservation "allegrex_mtc" 4
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "mtc"))
  "alu")

(define_insn_reservation "allegrex_load" 3
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "load"))
  "alu+allegrex_mem")

(define_insn_reservation "allegrex_fpload" 4
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "fpload"))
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
