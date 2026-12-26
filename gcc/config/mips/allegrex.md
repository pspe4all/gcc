;; DFA-based pipeline description for the Allegrex.
;; Copyright (C) 2026 Free Software Foundation, Inc.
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

;; The multiplier and the divider work beside the pipeline, which waits only
;; for an instruction that needs HI, LO or the unit before the end.  The other
;; instructions use the generic description.

(define_insn_reservation "allegrex_imul" 5
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "imul,imul3,imadd"))
  "imuldiv*5")

(define_insn_reservation "allegrex_idiv" 36
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "idiv"))
  "imuldiv*36")

(define_insn_reservation "allegrex_hilo" 1
  (and (eq_attr "cpu" "allegrex")
       (eq_attr "type" "mfhi,mflo,mthi,mtlo"))
  "imuldiv")
