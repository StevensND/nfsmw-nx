/*
 * Copyright 2011 Christoph Bumiller
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */

#include "codegen/nv50_ir.h"
#include <map>
#include <unordered_map>
#include <unordered_set>  // port 2009
#include <algorithm>  // port 163
#include <cmath>  // port 2009
#include <functional>
#include <limits>
#include <string>
#include <vector>
#include "codegen/nv50_ir_target.h"
#include "codegen/nv50_ir_build_util.h"

extern "C" {
#include "util/u_math.h"
}

namespace nv50_ir {

bool
Instruction::isNop() const
{
   if (op == OP_PHI || op == OP_SPLIT || op == OP_MERGE || op == OP_CONSTRAINT)
      return true;
   if (terminator || join) // XXX: should terminator imply flow ?
      return false;
   if (op == OP_ATOM)
      return false;
   if (!fixed && op == OP_NOP)
      return true;

   if (defExists(0) && def(0).rep()->reg.data.id < 0) {
      for (int d = 1; defExists(d); ++d)
         if (def(d).rep()->reg.data.id >= 0)
            WARN("part of vector result is unused !\n");
      return true;
   }

   if (op == OP_MOV || op == OP_UNION) {
      if (!getDef(0)->equals(getSrc(0)))
         return false;
      if (op == OP_UNION)
         if (!def(0).rep()->equals(getSrc(1)))
            return false;
      return true;
   }

   return false;
}

bool Instruction::isDead() const
{
   if (op == OP_STORE ||
       op == OP_EXPORT ||
       op == OP_ATOM ||
       op == OP_SUSTB || op == OP_SUSTP || op == OP_SUREDP || op == OP_SUREDB ||
       op == OP_WRSV)
      return false;

   for (int d = 0; defExists(d); ++d)
      if (getDef(d)->refCount() || getDef(d)->reg.data.id >= 0)
         return false;

   if (terminator || asFlow())
      return false;
   if (fixed)
      return false;

   return true;
};

// =============================================================================

class CopyPropagation : public Pass
{
private:
   virtual bool visit(BasicBlock *);
};

// Propagate all MOVs forward to make subsequent optimization easier, except if
// the sources stem from a phi, in which case we don't want to mess up potential
// swaps $rX <-> $rY, i.e. do not create live range overlaps of phi src and def.
bool
CopyPropagation::visit(BasicBlock *bb)
{
   Instruction *mov, *si, *next;

   for (mov = bb->getEntry(); mov; mov = next) {
      next = mov->next;
      if (mov->op != OP_MOV || mov->fixed || !mov->getSrc(0)->asLValue())
         continue;
      if (mov->getPredicate())
         continue;
      if (mov->def(0).getFile() != mov->src(0).getFile())
         continue;
      si = mov->getSrc(0)->getInsn();
      if (mov->getDef(0)->reg.data.id < 0 && si && si->op != OP_PHI) {
         // propagate
         mov->def(0).replace(mov->getSrc(0), false);
         delete_Instruction(prog, mov);
      }
   }
   return true;
}

// =============================================================================

class MergeSplits : public Pass
{
private:
   virtual bool visit(BasicBlock *);
};

// For SPLIT / MERGE pairs that operate on the same registers, replace the
// post-merge def with the SPLIT's source.
bool
MergeSplits::visit(BasicBlock *bb)
{
   Instruction *i, *next, *si;

   for (i = bb->getEntry(); i; i = next) {
      next = i->next;
      if (i->op != OP_MERGE || typeSizeof(i->dType) != 8)
         continue;
      si = i->getSrc(0)->getInsn();
      if (si->op != OP_SPLIT || si != i->getSrc(1)->getInsn())
         continue;
      i->def(0).replace(si->getSrc(0), false);
      delete_Instruction(prog, i);
   }

   return true;
}

// =============================================================================

class LoadPropagation : public Pass
{
private:
   virtual bool visit(BasicBlock *);

   void checkSwapSrc01(Instruction *);

   bool isCSpaceLoad(Instruction *);
   bool isImmdLoad(Instruction *);
   bool isAttribOrSharedLoad(Instruction *);
};

bool
LoadPropagation::isCSpaceLoad(Instruction *ld)
{
   return ld && ld->op == OP_LOAD && ld->src(0).getFile() == FILE_MEMORY_CONST;
}

bool
LoadPropagation::isImmdLoad(Instruction *ld)
{
   if (!ld || (ld->op != OP_MOV) ||
       ((typeSizeof(ld->dType) != 4) && (typeSizeof(ld->dType) != 8)))
      return false;

   // A 0 can be replaced with a register, so it doesn't count as an immediate.
   ImmediateValue val;
   return ld->src(0).getImmediate(val) && !val.isInteger(0);
}

bool
LoadPropagation::isAttribOrSharedLoad(Instruction *ld)
{
   return ld &&
      (ld->op == OP_VFETCH ||
       (ld->op == OP_LOAD &&
        (ld->src(0).getFile() == FILE_SHADER_INPUT ||
         ld->src(0).getFile() == FILE_MEMORY_SHARED)));
}

void
LoadPropagation::checkSwapSrc01(Instruction *insn)
{
   const Target *targ = prog->getTarget();
   if (!targ->getOpInfo(insn).commutative) {
      if (insn->op != OP_SET && insn->op != OP_SLCT &&
          insn->op != OP_SUB && insn->op != OP_XMAD)
         return;
      // XMAD is only commutative if both the CBCC and MRG flags are not set.
      if (insn->op == OP_XMAD &&
          (insn->subOp & NV50_IR_SUBOP_XMAD_CMODE_MASK) == NV50_IR_SUBOP_XMAD_CBCC)
         return;
      if (insn->op == OP_XMAD && (insn->subOp & NV50_IR_SUBOP_XMAD_MRG))
         return;
   }
   if (insn->src(1).getFile() != FILE_GPR)
      return;
   // This is the special OP_SET used for alphatesting, we can't reverse its
   // arguments as that will confuse the fixup code.
   if (insn->op == OP_SET && insn->subOp)
      return;

   Instruction *i0 = insn->getSrc(0)->getInsn();
   Instruction *i1 = insn->getSrc(1)->getInsn();

   // Swap sources to inline the less frequently used source. That way,
   // optimistically, it will eventually be able to remove the instruction.
   int i0refs = insn->getSrc(0)->refCount();
   int i1refs = insn->getSrc(1)->refCount();

   if ((isCSpaceLoad(i0) || isImmdLoad(i0)) && targ->insnCanLoad(insn, 1, i0)) {
      if ((!isImmdLoad(i1) && !isCSpaceLoad(i1)) ||
          !targ->insnCanLoad(insn, 1, i1) ||
          i0refs < i1refs)
         insn->swapSources(0, 1);
      else
         return;
   } else
   if (isAttribOrSharedLoad(i1)) {
      if (!isAttribOrSharedLoad(i0))
         insn->swapSources(0, 1);
      else
         return;
   } else {
      return;
   }

   if (insn->op == OP_SET || insn->op == OP_SET_AND ||
       insn->op == OP_SET_OR || insn->op == OP_SET_XOR)
      insn->asCmp()->setCond = reverseCondCode(insn->asCmp()->setCond);
   else
   if (insn->op == OP_SLCT)
      insn->asCmp()->setCond = inverseCondCode(insn->asCmp()->setCond);
   else
   if (insn->op == OP_SUB) {
      insn->src(0).mod = insn->src(0).mod ^ Modifier(NV50_IR_MOD_NEG);
      insn->src(1).mod = insn->src(1).mod ^ Modifier(NV50_IR_MOD_NEG);
   } else
   if (insn->op == OP_XMAD) {
      // swap h1 flags
      uint16_t h1 = (insn->subOp >> 1 & NV50_IR_SUBOP_XMAD_H1(0)) |
                    (insn->subOp << 1 & NV50_IR_SUBOP_XMAD_H1(1));
      insn->subOp = (insn->subOp & ~NV50_IR_SUBOP_XMAD_H1_MASK) | h1;
   }
}

bool
LoadPropagation::visit(BasicBlock *bb)
{
   const Target *targ = prog->getTarget();
   Instruction *next;

   for (Instruction *i = bb->getEntry(); i; i = next) {
      next = i->next;

      if (i->op == OP_CALL) // calls have args as sources, they must be in regs
         continue;

      if (i->op == OP_PFETCH) // pfetch expects arg1 to be a reg
         continue;

      if (i->srcExists(1))
         checkSwapSrc01(i);

      for (int s = 0; i->srcExists(s); ++s) {
         Instruction *ld = i->getSrc(s)->getInsn();

         if (!ld || ld->fixed || (ld->op != OP_LOAD && ld->op != OP_MOV))
            continue;
         if (!targ->insnCanLoad(i, s, ld))
            continue;

         // propagate !
         i->setSrc(s, ld->getSrc(0));
         if (ld->src(0).isIndirect(0))
            i->setIndirect(s, 0, ld->getIndirect(0, 0));

         if (ld->getDef(0)->refCount() == 0)
            delete_Instruction(prog, ld);
      }
   }
   return true;
}

// =============================================================================

class IndirectPropagation : public Pass
{
private:
   virtual bool visit(BasicBlock *);

   BuildUtil bld;
};

bool
IndirectPropagation::visit(BasicBlock *bb)
{
   const Target *targ = prog->getTarget();
   Instruction *next;

   for (Instruction *i = bb->getEntry(); i; i = next) {
      next = i->next;

      bld.setPosition(i, false);

      for (int s = 0; i->srcExists(s); ++s) {
         Instruction *insn;
         ImmediateValue imm;
         if (!i->src(s).isIndirect(0))
            continue;
         insn = i->getIndirect(s, 0)->getInsn();
         if (!insn)
            continue;
         if (insn->op == OP_ADD && !isFloatType(insn->dType)) {
            if (insn->src(0).getFile() != targ->nativeFile(FILE_ADDRESS) ||
                !insn->src(1).getImmediate(imm) ||
                !targ->insnCanLoadOffset(i, s, imm.reg.data.s32))
               continue;
            i->setIndirect(s, 0, insn->getSrc(0));
            i->setSrc(s, cloneShallow(func, i->getSrc(s)));
            i->src(s).get()->reg.data.offset += imm.reg.data.u32;
         } else if (insn->op == OP_SUB && !isFloatType(insn->dType)) {
            if (insn->src(0).getFile() != targ->nativeFile(FILE_ADDRESS) ||
                !insn->src(1).getImmediate(imm) ||
                !targ->insnCanLoadOffset(i, s, -imm.reg.data.s32))
               continue;
            i->setIndirect(s, 0, insn->getSrc(0));
            i->setSrc(s, cloneShallow(func, i->getSrc(s)));
            i->src(s).get()->reg.data.offset -= imm.reg.data.u32;
         } else if (insn->op == OP_MOV) {
            if (!insn->src(0).getImmediate(imm) ||
                !targ->insnCanLoadOffset(i, s, imm.reg.data.s32))
               continue;
            i->setIndirect(s, 0, NULL);
            i->setSrc(s, cloneShallow(func, i->getSrc(s)));
            i->src(s).get()->reg.data.offset += imm.reg.data.u32;
         } else if (insn->op == OP_SHLADD) {
            if (!insn->src(2).getImmediate(imm) ||
                !targ->insnCanLoadOffset(i, s, imm.reg.data.s32))
               continue;
            i->setIndirect(s, 0, bld.mkOp2v(
               OP_SHL, TYPE_U32, bld.getSSA(), insn->getSrc(0), insn->getSrc(1)));
            i->setSrc(s, cloneShallow(func, i->getSrc(s)));
            i->src(s).get()->reg.data.offset += imm.reg.data.u32;
         }
      }
   }
   return true;
}

// =============================================================================

// Evaluate constant expressions.
class ConstantFolding : public Pass
{
public:
   bool foldAll(Program *);

private:
   virtual bool visit(BasicBlock *);

   void expr(Instruction *, ImmediateValue&, ImmediateValue&);
   void expr(Instruction *, ImmediateValue&, ImmediateValue&, ImmediateValue&);
   /* true if i was deleted */
   bool opnd(Instruction *i, ImmediateValue&, int s);
   void opnd3(Instruction *, ImmediateValue&);

   void unary(Instruction *, const ImmediateValue&);

   void tryCollapseChainedMULs(Instruction *, const int s, ImmediateValue&);

   CmpInstruction *findOriginForTestWithZero(Value *);

   bool createMul(DataType ty, Value *def, Value *a, int64_t b, Value *c);

   unsigned int foldCount;

   BuildUtil bld;
};

// TODO: remember generated immediates and only revisit these
bool
ConstantFolding::foldAll(Program *prog)
{
   unsigned int iterCount = 0;
   do {
      foldCount = 0;
      if (!run(prog))
         return false;
   } while (foldCount && ++iterCount < 2);
   return true;
}

bool
ConstantFolding::visit(BasicBlock *bb)
{
   Instruction *i, *next;

   for (i = bb->getEntry(); i; i = next) {
      next = i->next;
      if (i->op == OP_MOV || i->op == OP_CALL)
         continue;

      ImmediateValue src0, src1, src2;

      if (i->srcExists(2) &&
          i->src(0).getImmediate(src0) &&
          i->src(1).getImmediate(src1) &&
          i->src(2).getImmediate(src2)) {
         expr(i, src0, src1, src2);
      } else
      if (i->srcExists(1) &&
          i->src(0).getImmediate(src0) && i->src(1).getImmediate(src1)) {
         expr(i, src0, src1);
      } else
      if (i->srcExists(0) && i->src(0).getImmediate(src0)) {
         if (opnd(i, src0, 0))
            continue;
      } else
      if (i->srcExists(1) && i->src(1).getImmediate(src1)) {
         if (opnd(i, src1, 1))
            continue;
      }
      if (i->srcExists(2) && i->src(2).getImmediate(src2))
         opnd3(i, src2);
   }
   return true;
}

CmpInstruction *
ConstantFolding::findOriginForTestWithZero(Value *value)
{
   if (!value)
      return NULL;
   Instruction *insn = value->getInsn();
   if (!insn)
      return NULL;

   if (insn->asCmp() && insn->op != OP_SLCT)
      return insn->asCmp();

   /* Sometimes mov's will sneak in as a result of other folding. This gets
    * cleaned up later.
    */
   if (insn->op == OP_MOV)
      return findOriginForTestWithZero(insn->getSrc(0));

   /* Deal with AND 1.0 here since nv50 can't fold into boolean float */
   if (insn->op == OP_AND) {
      int s = 0;
      ImmediateValue imm;
      if (!insn->src(s).getImmediate(imm)) {
         s = 1;
         if (!insn->src(s).getImmediate(imm))
            return NULL;
      }
      if (imm.reg.data.f32 != 1.0f)
         return NULL;
      /* TODO: Come up with a way to handle the condition being inverted */
      if (insn->src(!s).mod != Modifier(0))
         return NULL;
      return findOriginForTestWithZero(insn->getSrc(!s));
   }

   return NULL;
}

void
Modifier::applyTo(ImmediateValue& imm) const
{
   if (!bits) // avoid failure if imm.reg.type is unhandled (e.g. b128)
      return;
   switch (imm.reg.type) {
   case TYPE_F32:
      if (bits & NV50_IR_MOD_ABS)
         imm.reg.data.f32 = fabsf(imm.reg.data.f32);
      if (bits & NV50_IR_MOD_NEG)
         imm.reg.data.f32 = -imm.reg.data.f32;
      if (bits & NV50_IR_MOD_SAT) {
         if (imm.reg.data.f32 < 0.0f)
            imm.reg.data.f32 = 0.0f;
         else
         if (imm.reg.data.f32 > 1.0f)
            imm.reg.data.f32 = 1.0f;
      }
      assert(!(bits & NV50_IR_MOD_NOT));
      break;

   case TYPE_S8: // NOTE: will be extended
   case TYPE_S16:
   case TYPE_S32:
   case TYPE_U8: // NOTE: treated as signed
   case TYPE_U16:
   case TYPE_U32:
      if (bits & NV50_IR_MOD_ABS)
         imm.reg.data.s32 = (imm.reg.data.s32 >= 0) ?
            imm.reg.data.s32 : -imm.reg.data.s32;
      if (bits & NV50_IR_MOD_NEG)
         imm.reg.data.s32 = -imm.reg.data.s32;
      if (bits & NV50_IR_MOD_NOT)
         imm.reg.data.s32 = ~imm.reg.data.s32;
      break;

   case TYPE_F64:
      if (bits & NV50_IR_MOD_ABS)
         imm.reg.data.f64 = fabs(imm.reg.data.f64);
      if (bits & NV50_IR_MOD_NEG)
         imm.reg.data.f64 = -imm.reg.data.f64;
      if (bits & NV50_IR_MOD_SAT) {
         if (imm.reg.data.f64 < 0.0)
            imm.reg.data.f64 = 0.0;
         else
         if (imm.reg.data.f64 > 1.0)
            imm.reg.data.f64 = 1.0;
      }
      assert(!(bits & NV50_IR_MOD_NOT));
      break;

   default:
      assert(!"invalid/unhandled type");
      imm.reg.data.u64 = 0;
      break;
   }
}

operation
Modifier::getOp() const
{
   switch (bits) {
   case NV50_IR_MOD_ABS: return OP_ABS;
   case NV50_IR_MOD_NEG: return OP_NEG;
   case NV50_IR_MOD_SAT: return OP_SAT;
   case NV50_IR_MOD_NOT: return OP_NOT;
   case 0:
      return OP_MOV;
   default:
      return OP_CVT;
   }
}

void
ConstantFolding::expr(Instruction *i,
                      ImmediateValue &imm0, ImmediateValue &imm1)
{
   struct Storage *const a = &imm0.reg, *const b = &imm1.reg;
   struct Storage res;
   DataType type = i->dType;

   memset(&res.data, 0, sizeof(res.data));

   switch (i->op) {
   case OP_MAD:
   case OP_FMA:
   case OP_MUL:
      if (i->dnz && i->dType == TYPE_F32) {
         if (!isfinite(a->data.f32))
            a->data.f32 = 0.0f;
         if (!isfinite(b->data.f32))
            b->data.f32 = 0.0f;
      }
      switch (i->dType) {
      case TYPE_F32:
         res.data.f32 = a->data.f32 * b->data.f32 * exp2f(i->postFactor);
         break;
      case TYPE_F64: res.data.f64 = a->data.f64 * b->data.f64; break;
      case TYPE_S32:
         if (i->subOp == NV50_IR_SUBOP_MUL_HIGH) {
            res.data.s32 = ((int64_t)a->data.s32 * b->data.s32) >> 32;
            break;
         }
         /* fallthrough */
      case TYPE_U32:
         if (i->subOp == NV50_IR_SUBOP_MUL_HIGH) {
            res.data.u32 = ((uint64_t)a->data.u32 * b->data.u32) >> 32;
            break;
         }
         res.data.u32 = a->data.u32 * b->data.u32; break;
      default:
         return;
      }
      break;
   case OP_DIV:
      if (b->data.u32 == 0)
         break;
      switch (i->dType) {
      case TYPE_F32: res.data.f32 = a->data.f32 / b->data.f32; break;
      case TYPE_F64: res.data.f64 = a->data.f64 / b->data.f64; break;
      case TYPE_S32: res.data.s32 = a->data.s32 / b->data.s32; break;
      case TYPE_U32: res.data.u32 = a->data.u32 / b->data.u32; break;
      default:
         return;
      }
      break;
   case OP_ADD:
      switch (i->dType) {
      case TYPE_F32: res.data.f32 = a->data.f32 + b->data.f32; break;
      case TYPE_F64: res.data.f64 = a->data.f64 + b->data.f64; break;
      case TYPE_S32:
      case TYPE_U32: res.data.u32 = a->data.u32 + b->data.u32; break;
      default:
         return;
      }
      break;
   case OP_SUB:
      switch (i->dType) {
      case TYPE_F32: res.data.f32 = a->data.f32 - b->data.f32; break;
      case TYPE_F64: res.data.f64 = a->data.f64 - b->data.f64; break;
      case TYPE_S32:
      case TYPE_U32: res.data.u32 = a->data.u32 - b->data.u32; break;
      default:
         return;
      }
      break;
   case OP_POW:
      switch (i->dType) {
      case TYPE_F32: res.data.f32 = pow(a->data.f32, b->data.f32); break;
      case TYPE_F64: res.data.f64 = pow(a->data.f64, b->data.f64); break;
      default:
         return;
      }
      break;
   case OP_MAX:
      switch (i->dType) {
      case TYPE_F32: res.data.f32 = MAX2(a->data.f32, b->data.f32); break;
      case TYPE_F64: res.data.f64 = MAX2(a->data.f64, b->data.f64); break;
      case TYPE_S32: res.data.s32 = MAX2(a->data.s32, b->data.s32); break;
      case TYPE_U32: res.data.u32 = MAX2(a->data.u32, b->data.u32); break;
      default:
         return;
      }
      break;
   case OP_MIN:
      switch (i->dType) {
      case TYPE_F32: res.data.f32 = MIN2(a->data.f32, b->data.f32); break;
      case TYPE_F64: res.data.f64 = MIN2(a->data.f64, b->data.f64); break;
      case TYPE_S32: res.data.s32 = MIN2(a->data.s32, b->data.s32); break;
      case TYPE_U32: res.data.u32 = MIN2(a->data.u32, b->data.u32); break;
      default:
         return;
      }
      break;
   case OP_AND:
      res.data.u64 = a->data.u64 & b->data.u64;
      break;
   case OP_OR:
      res.data.u64 = a->data.u64 | b->data.u64;
      break;
   case OP_XOR:
      res.data.u64 = a->data.u64 ^ b->data.u64;
      break;
   case OP_SHL:
      res.data.u32 = a->data.u32 << b->data.u32;
      break;
   case OP_SHR:
      switch (i->dType) {
      case TYPE_S32: res.data.s32 = a->data.s32 >> b->data.u32; break;
      case TYPE_U32: res.data.u32 = a->data.u32 >> b->data.u32; break;
      default:
         return;
      }
      break;
   case OP_SLCT:
      if (a->data.u32 != b->data.u32)
         return;
      res.data.u32 = a->data.u32;
      break;
   case OP_EXTBF: {
      int offset = b->data.u32 & 0xff;
      int width = (b->data.u32 >> 8) & 0xff;
      int rshift = offset;
      int lshift = 0;
      if (width == 0) {
         res.data.u32 = 0;
         break;
      }
      if (width + offset < 32) {
         rshift = 32 - width;
         lshift = 32 - width - offset;
      }
      if (i->subOp == NV50_IR_SUBOP_EXTBF_REV)
         res.data.u32 = util_bitreverse(a->data.u32);
      else
         res.data.u32 = a->data.u32;
      switch (i->dType) {
      case TYPE_S32: res.data.s32 = (res.data.s32 << lshift) >> rshift; break;
      case TYPE_U32: res.data.u32 = (res.data.u32 << lshift) >> rshift; break;
      default:
         return;
      }
      break;
   }
   case OP_POPCNT:
      res.data.u32 = util_bitcount(a->data.u32 & b->data.u32);
      break;
   case OP_PFETCH:
      // The two arguments to pfetch are logically added together. Normally
      // the second argument will not be constant, but that can happen.
      res.data.u32 = a->data.u32 + b->data.u32;
      type = TYPE_U32;
      break;
   case OP_MERGE:
      switch (i->dType) {
      case TYPE_U64:
      case TYPE_S64:
      case TYPE_F64:
         res.data.u64 = (((uint64_t)b->data.u32) << 32) | a->data.u32;
         break;
      default:
         return;
      }
      break;
   default:
      return;
   }
   ++foldCount;

   i->src(0).mod = Modifier(0);
   i->src(1).mod = Modifier(0);
   i->postFactor = 0;

   i->setSrc(0, new_ImmediateValue(i->bb->getProgram(), res.data.u32));
   i->setSrc(1, NULL);

   i->getSrc(0)->reg.data = res.data;
   i->getSrc(0)->reg.type = type;
   i->getSrc(0)->reg.size = typeSizeof(type);

   switch (i->op) {
   case OP_MAD:
   case OP_FMA: {
      ImmediateValue src0, src1 = *i->getSrc(0)->asImm();

      // Move the immediate into position 1, where we know it might be
      // emittable. However it might not be anyways, as there may be other
      // restrictions, so move it into a separate LValue.
      bld.setPosition(i, false);
      i->op = OP_ADD;
      i->dnz = 0;
      i->setSrc(1, bld.mkMov(bld.getSSA(type), i->getSrc(0), type)->getDef(0));
      i->setSrc(0, i->getSrc(2));
      i->src(0).mod = i->src(2).mod;
      i->setSrc(2, NULL);

      if (i->src(0).getImmediate(src0))
         expr(i, src0, src1);
      else
         opnd(i, src1, 1);
      break;
   }
   case OP_PFETCH:
      // Leave PFETCH alone... we just folded its 2 args into 1.
      break;
   default:
      i->op = i->saturate ? OP_SAT : OP_MOV;
      if (i->saturate)
         unary(i, *i->getSrc(0)->asImm());
      break;
   }
   i->subOp = 0;
}

void
ConstantFolding::expr(Instruction *i,
                      ImmediateValue &imm0,
                      ImmediateValue &imm1,
                      ImmediateValue &imm2)
{
   struct Storage *const a = &imm0.reg, *const b = &imm1.reg, *const c = &imm2.reg;
   struct Storage res;

   memset(&res.data, 0, sizeof(res.data));

   switch (i->op) {
   case OP_INSBF: {
      int offset = b->data.u32 & 0xff;
      int width = (b->data.u32 >> 8) & 0xff;
      unsigned bitmask = ((1 << width) - 1) << offset;
      res.data.u32 = ((a->data.u32 << offset) & bitmask) | (c->data.u32 & ~bitmask);
      break;
   }
   case OP_MAD:
   case OP_FMA: {
      switch (i->dType) {
      case TYPE_F32:
         res.data.f32 = a->data.f32 * b->data.f32 * exp2f(i->postFactor) +
            c->data.f32;
         break;
      case TYPE_F64:
         res.data.f64 = a->data.f64 * b->data.f64 + c->data.f64;
         break;
      case TYPE_S32:
         if (i->subOp == NV50_IR_SUBOP_MUL_HIGH) {
            res.data.s32 = ((int64_t)a->data.s32 * b->data.s32 >> 32) + c->data.s32;
            break;
         }
         /* fallthrough */
      case TYPE_U32:
         if (i->subOp == NV50_IR_SUBOP_MUL_HIGH) {
            res.data.u32 = ((uint64_t)a->data.u32 * b->data.u32 >> 32) + c->data.u32;
            break;
         }
         res.data.u32 = a->data.u32 * b->data.u32 + c->data.u32;
         break;
      default:
         return;
      }
      break;
   }
   case OP_SHLADD:
      res.data.u32 = (a->data.u32 << b->data.u32) + c->data.u32;
      break;
   default:
      return;
   }

   ++foldCount;
   i->src(0).mod = Modifier(0);
   i->src(1).mod = Modifier(0);
   i->src(2).mod = Modifier(0);

   i->setSrc(0, new_ImmediateValue(i->bb->getProgram(), res.data.u32));
   i->setSrc(1, NULL);
   i->setSrc(2, NULL);

   i->getSrc(0)->reg.data = res.data;
   i->getSrc(0)->reg.type = i->dType;
   i->getSrc(0)->reg.size = typeSizeof(i->dType);

   i->op = OP_MOV;
}

void
ConstantFolding::unary(Instruction *i, const ImmediateValue &imm)
{
   Storage res;

   if (i->dType != TYPE_F32)
      return;
   switch (i->op) {
   case OP_NEG: res.data.f32 = -imm.reg.data.f32; break;
   case OP_ABS: res.data.f32 = fabsf(imm.reg.data.f32); break;
   case OP_SAT: res.data.f32 = CLAMP(imm.reg.data.f32, 0.0f, 1.0f); break;
   case OP_RCP: res.data.f32 = 1.0f / imm.reg.data.f32; break;
   case OP_RSQ: res.data.f32 = 1.0f / sqrtf(imm.reg.data.f32); break;
   case OP_LG2: res.data.f32 = log2f(imm.reg.data.f32); break;
   case OP_EX2: res.data.f32 = exp2f(imm.reg.data.f32); break;
   case OP_SIN: res.data.f32 = sinf(imm.reg.data.f32); break;
   case OP_COS: res.data.f32 = cosf(imm.reg.data.f32); break;
   case OP_SQRT: res.data.f32 = sqrtf(imm.reg.data.f32); break;
   case OP_PRESIN:
   case OP_PREEX2:
      // these should be handled in subsequent OP_SIN/COS/EX2
      res.data.f32 = imm.reg.data.f32;
      break;
   default:
      return;
   }
   i->op = OP_MOV;
   i->setSrc(0, new_ImmediateValue(i->bb->getProgram(), res.data.f32));
   i->src(0).mod = Modifier(0);
}

void
ConstantFolding::tryCollapseChainedMULs(Instruction *mul2,
                                        const int s, ImmediateValue& imm2)
{
   const int t = s ? 0 : 1;
   Instruction *insn;
   Instruction *mul1 = NULL; // mul1 before mul2
   int e = 0;
   float f = imm2.reg.data.f32 * exp2f(mul2->postFactor);
   ImmediateValue imm1;

   assert(mul2->op == OP_MUL && mul2->dType == TYPE_F32);

   if (mul2->getSrc(t)->refCount() == 1) {
      insn = mul2->getSrc(t)->getInsn();
      if (!mul2->src(t).mod && insn->op == OP_MUL && insn->dType == TYPE_F32)
         mul1 = insn;
      if (mul1 && !mul1->saturate) {
         int s1;

         if (mul1->src(s1 = 0).getImmediate(imm1) ||
             mul1->src(s1 = 1).getImmediate(imm1)) {
            bld.setPosition(mul1, false);
            // a = mul r, imm1
            // d = mul a, imm2 -> d = mul r, (imm1 * imm2)
            mul1->setSrc(s1, bld.loadImm(NULL, f * imm1.reg.data.f32));
            mul1->src(s1).mod = Modifier(0);
            mul2->def(0).replace(mul1->getDef(0), false);
            mul1->saturate = mul2->saturate;
         } else
         // Port 521 (lp3-nx's uam patch 9, 2026-11-27, chained-MUL postFactor): mul1's own postFactor, from an earlier
         // "b = mul a, imm; d = mul b, c" fold below, is part of the product. Upstream checked f alone and overwrote that
         // postFactor with e, losing a power of two (Lost Planet 3's DOF downsample PS 3A34F86A69F1CAB5: rgb x4). The
         // combined exponent is checked now; out of +-3 there is no fold and mul2 stays. tools/tests/uam_chained_mul_test.py.
         if (prog->getTarget()->isPostMultiplySupported(OP_MUL, f * exp2f(mul1->postFactor), e)) {
            // c = mul a, b
            // d = mul c, imm   -> d = mul_x_imm a, b
            mul1->postFactor = e;
            mul2->def(0).replace(mul1->getDef(0), false);
            if (f < 0)
               mul1->src(0).mod *= Modifier(NV50_IR_MOD_NEG);
            mul1->saturate = mul2->saturate;
         }
         return;
      }
   }
   if (mul2->getDef(0)->refCount() == 1 && !mul2->saturate) {
      // b = mul a, imm
      // d = mul b, c   -> d = mul_x_imm a, c
      int s2, t2;
      insn = (*mul2->getDef(0)->uses.begin())->getInsn();
      if (!insn)
         return;
      mul1 = mul2;
      mul2 = NULL;
      s2 = insn->getSrc(0) == mul1->getDef(0) ? 0 : 1;
      t2 = s2 ? 0 : 1;
      if (insn->op == OP_MUL && insn->dType == TYPE_F32)
         if (!insn->src(s2).mod && !insn->src(t2).getImmediate(imm1))
            mul2 = insn;
      // Port 521 (lp3-nx's uam patch 9): likewise the consumer's own postFactor (from an earlier fold into it).
      if (mul2 && prog->getTarget()->isPostMultiplySupported(OP_MUL, f * exp2f(mul2->postFactor), e)) {
         mul2->postFactor = e;
         mul2->setSrc(s2, mul1->src(t));
         if (f < 0)
            mul2->src(s2).mod *= Modifier(NV50_IR_MOD_NEG);
      }
   }
}

void
ConstantFolding::opnd3(Instruction *i, ImmediateValue &imm2)
{
   switch (i->op) {
   case OP_MAD:
   case OP_FMA:
      if (imm2.isInteger(0)) {
         i->op = OP_MUL;
         i->setSrc(2, NULL);
         foldCount++;
         return;
      }
      break;
   case OP_SHLADD:
      if (imm2.isInteger(0)) {
         i->op = OP_SHL;
         i->setSrc(2, NULL);
         foldCount++;
         return;
      }
      break;
   default:
      return;
   }
}

bool
ConstantFolding::createMul(DataType ty, Value *def, Value *a, int64_t b, Value *c)
{
   const Target *target = prog->getTarget();
   int64_t absB = llabs(b);

   //a * (2^shl) -> a << shl
   if (b >= 0 && util_is_power_of_two_or_zero64(b)) {
      int shl = util_logbase2_64(b);

      Value *res = c ? bld.getSSA(typeSizeof(ty)) : def;
      bld.mkOp2(OP_SHL, ty, res, a, bld.mkImm(shl));
      if (c)
         bld.mkOp2(OP_ADD, ty, def, res, c);

      return true;
   }

   //a * (2^shl + 1) -> a << shl + a
   //a * -(2^shl + 1) -> -a << shl + a
   //a * (2^shl - 1) -> a << shl - a
   //a * -(2^shl - 1) -> -a << shl - a
   if (typeSizeof(ty) == 4 &&
       (util_is_power_of_two_or_zero64(absB - 1) ||
        util_is_power_of_two_or_zero64(absB + 1)) &&
       target->isOpSupported(OP_SHLADD, TYPE_U32)) {
      bool subA = util_is_power_of_two_or_zero64(absB + 1);
      int shl = subA ? util_logbase2_64(absB + 1) : util_logbase2_64(absB - 1);

      Value *res = c ? bld.getSSA() : def;
      Instruction *insn = bld.mkOp3(OP_SHLADD, TYPE_U32, res, a, bld.mkImm(shl), a);
      if (b < 0)
         insn->src(0).mod = Modifier(NV50_IR_MOD_NEG);
      if (subA)
         insn->src(2).mod = Modifier(NV50_IR_MOD_NEG);

      if (c)
         bld.mkOp2(OP_ADD, TYPE_U32, def, res, c);

      return true;
   }

   if (typeSizeof(ty) == 4 && b >= 0 && b <= 0xffff &&
       target->isOpSupported(OP_XMAD, TYPE_U32)) {
      Value *tmp = bld.mkOp3v(OP_XMAD, TYPE_U32, bld.getSSA(),
                              a, bld.mkImm((uint32_t)b), c ? c : bld.mkImm(0));
      bld.mkOp3(OP_XMAD, TYPE_U32, def, a, bld.mkImm((uint32_t)b), tmp)->subOp =
         NV50_IR_SUBOP_XMAD_PSL | NV50_IR_SUBOP_XMAD_H1(0);

      return true;
   }

   return false;
}

bool
ConstantFolding::opnd(Instruction *i, ImmediateValue &imm0, int s)
{
   const int t = !s;
   const operation op = i->op;
   Instruction *newi = i;
   bool deleted = false;

   switch (i->op) {
   case OP_SPLIT: {
      bld.setPosition(i, false);

      uint8_t size = i->getDef(0)->reg.size;
      uint8_t bitsize = size * 8;
      uint32_t mask = (1ULL << bitsize) - 1;
      assert(bitsize <= 32);

      uint64_t val = imm0.reg.data.u64;
      for (int8_t d = 0; i->defExists(d); ++d) {
         Value *def = i->getDef(d);
         assert(def->reg.size == size);

         newi = bld.mkMov(def, bld.mkImm((uint32_t)(val & mask)), TYPE_U32);
         val >>= bitsize;
      }
      delete_Instruction(prog, i);
      deleted = true;
      break;
   }
   case OP_MUL:
      if (i->dType == TYPE_F32 && !i->precise)
         tryCollapseChainedMULs(i, s, imm0);

      if (i->subOp == NV50_IR_SUBOP_MUL_HIGH) {
         assert(!isFloatType(i->sType));
         if (imm0.isInteger(1) && i->dType == TYPE_S32) {
            bld.setPosition(i, false);
            // Need to set to the sign value, which is a compare.
            newi = bld.mkCmp(OP_SET, CC_LT, TYPE_S32, i->getDef(0),
                             TYPE_S32, i->getSrc(t), bld.mkImm(0));
            delete_Instruction(prog, i);
            deleted = true;
         } else if (imm0.isInteger(0) || imm0.isInteger(1)) {
            // The high bits can't be set in this case (either mul by 0 or
            // unsigned by 1)
            i->op = OP_MOV;
            i->subOp = 0;
            i->setSrc(0, new_ImmediateValue(prog, 0u));
            i->src(0).mod = Modifier(0);
            i->setSrc(1, NULL);
         } else if (!imm0.isNegative() && imm0.isPow2()) {
            // Translate into a shift
            imm0.applyLog2();
            i->op = OP_SHR;
            i->subOp = 0;
            imm0.reg.data.u32 = 32 - imm0.reg.data.u32;
            i->setSrc(0, i->getSrc(t));
            i->src(0).mod = i->src(t).mod;
            i->setSrc(1, new_ImmediateValue(prog, imm0.reg.data.u32));
            i->src(1).mod = 0;
         }
      } else
      if (imm0.isInteger(0)) {
         i->op = OP_MOV;
         i->setSrc(0, new_ImmediateValue(prog, 0u));
         i->src(0).mod = Modifier(0);
         i->postFactor = 0;
         i->setSrc(1, NULL);
      } else
      if (!i->postFactor && (imm0.isInteger(1) || imm0.isInteger(-1))) {
         if (imm0.isNegative())
            i->src(t).mod = i->src(t).mod ^ Modifier(NV50_IR_MOD_NEG);
         i->op = i->src(t).mod.getOp();
         if (s == 0) {
            i->setSrc(0, i->getSrc(1));
            i->src(0).mod = i->src(1).mod;
            i->src(1).mod = 0;
         }
         if (i->op != OP_CVT)
            i->src(0).mod = 0;
         i->setSrc(1, NULL);
      } else
      if (!i->postFactor && (imm0.isInteger(2) || imm0.isInteger(-2))) {
         if (imm0.isNegative())
            i->src(t).mod = i->src(t).mod ^ Modifier(NV50_IR_MOD_NEG);
         i->op = OP_ADD;
         i->dnz = 0;
         i->setSrc(s, i->getSrc(t));
         i->src(s).mod = i->src(t).mod;
      } else
      if (!isFloatType(i->dType) && !i->src(t).mod) {
         bld.setPosition(i, false);
         int64_t b = typeSizeof(i->dType) == 8 ? imm0.reg.data.s64 : imm0.reg.data.s32;
         if (createMul(i->dType, i->getDef(0), i->getSrc(t), b, NULL)) {
            delete_Instruction(prog, i);
            deleted = true;
         }
      } else
      if (i->postFactor && i->sType == TYPE_F32) {
         /* Can't emit a postfactor with an immediate, have to fold it in */
         i->setSrc(s, new_ImmediateValue(
                      prog, imm0.reg.data.f32 * exp2f(i->postFactor)));
         i->postFactor = 0;
      }
      break;
   case OP_FMA:
   case OP_MAD:
      if (imm0.isInteger(0)) {
         i->setSrc(0, i->getSrc(2));
         i->src(0).mod = i->src(2).mod;
         i->setSrc(1, NULL);
         i->setSrc(2, NULL);
         i->op = i->src(0).mod.getOp();
         if (i->op != OP_CVT)
            i->src(0).mod = 0;
      } else
      if (i->subOp != NV50_IR_SUBOP_MUL_HIGH &&
          (imm0.isInteger(1) || imm0.isInteger(-1))) {
         if (imm0.isNegative())
            i->src(t).mod = i->src(t).mod ^ Modifier(NV50_IR_MOD_NEG);
         if (s == 0) {
            i->setSrc(0, i->getSrc(1));
            i->src(0).mod = i->src(1).mod;
         }
         i->setSrc(1, i->getSrc(2));
         i->src(1).mod = i->src(2).mod;
         i->setSrc(2, NULL);
         i->dnz = 0;
         i->op = OP_ADD;
      } else
      if (!isFloatType(i->dType) && !i->subOp && !i->src(t).mod && !i->src(2).mod) {
         bld.setPosition(i, false);
         int64_t b = typeSizeof(i->dType) == 8 ? imm0.reg.data.s64 : imm0.reg.data.s32;
         if (createMul(i->dType, i->getDef(0), i->getSrc(t), b, i->getSrc(2))) {
            delete_Instruction(prog, i);
            deleted = true;
         }
      }
      break;
   case OP_SUB:
      if (imm0.isInteger(0) && s == 0 && typeSizeof(i->dType) == 8 &&
          !isFloatType(i->dType))
         break;
      /* fallthrough */
   case OP_ADD:
      if (i->usesFlags())
         break;
      if (imm0.isInteger(0)) {
         if (s == 0) {
            i->setSrc(0, i->getSrc(1));
            i->src(0).mod = i->src(1).mod;
            if (i->op == OP_SUB)
               i->src(0).mod = i->src(0).mod ^ Modifier(NV50_IR_MOD_NEG);
         }
         i->setSrc(1, NULL);
         i->op = i->src(0).mod.getOp();
         if (i->op != OP_CVT)
            i->src(0).mod = Modifier(0);
      }
      break;

   case OP_DIV:
      if (s != 1 || (i->dType != TYPE_S32 && i->dType != TYPE_U32))
         break;
      bld.setPosition(i, false);
      if (imm0.reg.data.u32 == 0) {
         break;
      } else
      if (imm0.reg.data.u32 == 1) {
         i->op = OP_MOV;
         i->setSrc(1, NULL);
      } else
      if (i->dType == TYPE_U32 && imm0.isPow2()) {
         i->op = OP_SHR;
         i->setSrc(1, bld.mkImm(util_logbase2(imm0.reg.data.u32)));
      } else
      if (i->dType == TYPE_U32) {
         Instruction *mul;
         Value *tA, *tB;
         const uint32_t d = imm0.reg.data.u32;
         uint32_t m;
         int r, s;
         uint32_t l = util_logbase2(d);
         if (((uint32_t)1 << l) < d)
            ++l;
         m = (((uint64_t)1 << 32) * (((uint64_t)1 << l) - d)) / d + 1;
         r = l ? 1 : 0;
         s = l ? (l - 1) : 0;

         tA = bld.getSSA();
         tB = bld.getSSA();
         mul = bld.mkOp2(OP_MUL, TYPE_U32, tA, i->getSrc(0),
                         bld.loadImm(NULL, m));
         mul->subOp = NV50_IR_SUBOP_MUL_HIGH;
         bld.mkOp2(OP_SUB, TYPE_U32, tB, i->getSrc(0), tA);
         tA = bld.getSSA();
         if (r)
            bld.mkOp2(OP_SHR, TYPE_U32, tA, tB, bld.mkImm(r));
         else
            tA = tB;
         tB = s ? bld.getSSA() : i->getDef(0);
         newi = bld.mkOp2(OP_ADD, TYPE_U32, tB, mul->getDef(0), tA);
         if (s)
            bld.mkOp2(OP_SHR, TYPE_U32, i->getDef(0), tB, bld.mkImm(s));

         delete_Instruction(prog, i);
         deleted = true;
      } else
      if (imm0.reg.data.s32 == -1) {
         i->op = OP_NEG;
         i->setSrc(1, NULL);
      } else {
         LValue *tA, *tB;
         LValue *tD;
         const int32_t d = imm0.reg.data.s32;
         int32_t m;
         int32_t l = util_logbase2(static_cast<unsigned>(abs(d)));
         if ((1 << l) < abs(d))
            ++l;
         if (!l)
            l = 1;
         m = ((uint64_t)1 << (32 + l - 1)) / abs(d) + 1 - ((uint64_t)1 << 32);

         tA = bld.getSSA();
         tB = bld.getSSA();
         bld.mkOp3(OP_MAD, TYPE_S32, tA, i->getSrc(0), bld.loadImm(NULL, m),
                   i->getSrc(0))->subOp = NV50_IR_SUBOP_MUL_HIGH;
         if (l > 1)
            bld.mkOp2(OP_SHR, TYPE_S32, tB, tA, bld.mkImm(l - 1));
         else
            tB = tA;
         tA = bld.getSSA();
         bld.mkCmp(OP_SET, CC_LT, TYPE_S32, tA, TYPE_S32, i->getSrc(0), bld.mkImm(0));
         tD = (d < 0) ? bld.getSSA() : i->getDef(0)->asLValue();
         newi = bld.mkOp2(OP_SUB, TYPE_U32, tD, tB, tA);
         if (d < 0)
            bld.mkOp1(OP_NEG, TYPE_S32, i->getDef(0), tB);

         delete_Instruction(prog, i);
         deleted = true;
      }
      break;

   case OP_MOD:
      if (s == 1 && imm0.isPow2()) {
         bld.setPosition(i, false);
         if (i->sType == TYPE_U32) {
            i->op = OP_AND;
            i->setSrc(1, bld.loadImm(NULL, imm0.reg.data.u32 - 1));
         } else if (i->sType == TYPE_S32) {
            // Do it on the absolute value of the input, and then restore the
            // sign. The only odd case is MIN_INT, but that should work out
            // as well, since MIN_INT mod any power of 2 is 0.
            //
            // Technically we don't have to do any of this since MOD is
            // undefined with negative arguments in GLSL, but this seems like
            // the nice thing to do.
            Value *abs = bld.mkOp1v(OP_ABS, TYPE_S32, bld.getSSA(), i->getSrc(0));
            Value *neg, *v1, *v2;
            bld.mkCmp(OP_SET, CC_LT, TYPE_S32,
                      (neg = bld.getSSA(1, prog->getTarget()->nativeFile(FILE_PREDICATE))),
                      TYPE_S32, i->getSrc(0), bld.loadImm(NULL, 0));
            Value *mod = bld.mkOp2v(OP_AND, TYPE_U32, bld.getSSA(), abs,
                                    bld.loadImm(NULL, imm0.reg.data.u32 - 1));
            bld.mkOp1(OP_NEG, TYPE_S32, (v1 = bld.getSSA()), mod)
               ->setPredicate(CC_P, neg);
            bld.mkOp1(OP_MOV, TYPE_S32, (v2 = bld.getSSA()), mod)
               ->setPredicate(CC_NOT_P, neg);
            newi = bld.mkOp2(OP_UNION, TYPE_S32, i->getDef(0), v1, v2);

            delete_Instruction(prog, i);
            deleted = true;
         }
      } else if (s == 1) {
         // In this case, we still want the optimized lowering that we get
         // from having division by an immediate.
         //
         // a % b == a - (a/b) * b
         bld.setPosition(i, false);
         Value *div = bld.mkOp2v(OP_DIV, i->sType, bld.getSSA(),
                                 i->getSrc(0), i->getSrc(1));
         newi = bld.mkOp2(OP_ADD, i->sType, i->getDef(0), i->getSrc(0),
                          bld.mkOp2v(OP_MUL, i->sType, bld.getSSA(), div, i->getSrc(1)));
         // TODO: Check that target supports this. In this case, we know that
         // all backends do.
         newi->src(1).mod = Modifier(NV50_IR_MOD_NEG);

         delete_Instruction(prog, i);
         deleted = true;
      }
      break;

   case OP_SET: // TODO: SET_AND,OR,XOR
   {
      /* This optimizes the case where the output of a set is being compared
       * to zero. Since the set can only produce 0/-1 (int) or 0/1 (float), we
       * can be a lot cleverer in our comparison.
       */
      CmpInstruction *si = findOriginForTestWithZero(i->getSrc(t));
      CondCode cc, ccZ;
      if (imm0.reg.data.u32 != 0 || !si)
         return false;
      cc = si->setCond;
      ccZ = (CondCode)((unsigned int)i->asCmp()->setCond & ~CC_U);
      // We do everything assuming var (cmp) 0, reverse the condition if 0 is
      // first.
      if (s == 0)
         ccZ = reverseCondCode(ccZ);
      // If there is a negative modifier, we need to undo that, by flipping
      // the comparison to zero.
      if (i->src(t).mod.neg())
         ccZ = reverseCondCode(ccZ);
      // If this is a signed comparison, we expect the input to be a regular
      // boolean, i.e. 0/-1. However the rest of the logic assumes that true
      // is positive, so just flip the sign.
      if (i->sType == TYPE_S32) {
         assert(!isFloatType(si->dType));
         ccZ = reverseCondCode(ccZ);
      }
      // Uam patch 10 (wwe2k14-nx, its 67cdf629, 2026-11-06; base port 535): an origin SET_AND / SET_OR / SET_XOR (the
      // compare combined with a predicate) folds only when the test keeps its result (bool > 0, bool != 0). Inverting
      // just its condition is not its inverse (!(a && p) is !a || !p), and bool >= 0 is true, not "cond && p". It
      // turned !(0 < c && c <= 0.5) into c > 0.5: WWE 2K14's font vertex shader (D4FEAC17) set its colour-fill flag
      // for c = 0 and drew text as white blocks.
      if (si->op != OP_SET && ccZ != CC_GT && ccZ != CC_NE)
         return false;
      switch (ccZ) {
      case CC_LT: cc = CC_FL; break; // bool < 0 -- this is never true
      case CC_GE: cc = CC_TR; break; // bool >= 0 -- this is always true
      case CC_EQ: cc = inverseCondCode(cc); break; // bool == 0 -- !bool
      case CC_LE: cc = inverseCondCode(cc); break; // bool <= 0 -- !bool
      case CC_GT: break; // bool > 0 -- bool
      case CC_NE: break; // bool != 0 -- bool
      default:
         return false;
      }

      // Update the condition of this SET to be identical to the origin set,
      // but with the updated condition code. The original SET should get
      // DCE'd, ideally.
      i->op = si->op;
      i->asCmp()->setCond = cc;
      i->setSrc(0, si->src(0));
      i->setSrc(1, si->src(1));
      if (si->srcExists(2))
         i->setSrc(2, si->src(2));
      i->sType = si->sType;
   }
      break;

   case OP_AND:
   {
      Instruction *src = i->getSrc(t)->getInsn();
      ImmediateValue imm1;
      if (imm0.reg.data.u32 == 0) {
         i->op = OP_MOV;
         i->setSrc(0, new_ImmediateValue(prog, 0u));
         i->src(0).mod = Modifier(0);
         i->setSrc(1, NULL);
      } else if (imm0.reg.data.u32 == ~0U) {
         i->op = i->src(t).mod.getOp();
         if (t) {
            i->setSrc(0, i->getSrc(t));
            i->src(0).mod = i->src(t).mod;
         }
         i->setSrc(1, NULL);
      } else if (src->asCmp()) {
         CmpInstruction *cmp = src->asCmp();
         if (!cmp || cmp->op == OP_SLCT || cmp->getDef(0)->refCount() > 1)
            return false;
         if (!prog->getTarget()->isOpSupported(cmp->op, TYPE_F32))
            return false;
         if (imm0.reg.data.f32 != 1.0)
            return false;
         if (cmp->dType != TYPE_U32)
            return false;

         cmp->dType = TYPE_F32;
         if (i->src(t).mod != Modifier(0)) {
            assert(i->src(t).mod == Modifier(NV50_IR_MOD_NOT));
            i->src(t).mod = Modifier(0);
            cmp->setCond = inverseCondCode(cmp->setCond);
         }
         i->op = OP_MOV;
         i->setSrc(s, NULL);
         if (t) {
            i->setSrc(0, i->getSrc(t));
            i->setSrc(t, NULL);
         }
      } else if (prog->getTarget()->isOpSupported(OP_EXTBF, TYPE_U32) &&
                 src->op == OP_SHR &&
                 src->src(1).getImmediate(imm1) &&
                 i->src(t).mod == Modifier(0) &&
                 util_is_power_of_two_or_zero(imm0.reg.data.u32 + 1)) {
         // low byte = offset, high byte = width
         uint32_t ext = (util_last_bit(imm0.reg.data.u32) << 8) | imm1.reg.data.u32;
         i->op = OP_EXTBF;
         i->setSrc(0, src->getSrc(0));
         i->setSrc(1, new_ImmediateValue(prog, ext));
      } else if (src->op == OP_SHL &&
                 src->src(1).getImmediate(imm1) &&
                 i->src(t).mod == Modifier(0) &&
                 util_is_power_of_two_or_zero(~imm0.reg.data.u32 + 1) &&
                 util_last_bit(~imm0.reg.data.u32) <= imm1.reg.data.u32) {
         i->op = OP_MOV;
         i->setSrc(s, NULL);
         if (t) {
            i->setSrc(0, i->getSrc(t));
            i->setSrc(t, NULL);
         }
      }
   }
      break;

   case OP_SHL:
   {
      if (s != 1 || i->src(0).mod != Modifier(0))
         break;
      // try to concatenate shifts
      Instruction *si = i->getSrc(0)->getInsn();
      if (!si)
         break;
      ImmediateValue imm1;
      switch (si->op) {
      case OP_SHL:
         if (si->src(1).getImmediate(imm1)) {
            bld.setPosition(i, false);
            i->setSrc(0, si->getSrc(0));
            i->setSrc(1, bld.loadImm(NULL, imm0.reg.data.u32 + imm1.reg.data.u32));
         }
         break;
      case OP_SHR:
         if (si->src(1).getImmediate(imm1) && imm0.reg.data.u32 == imm1.reg.data.u32) {
            bld.setPosition(i, false);
            i->op = OP_AND;
            i->setSrc(0, si->getSrc(0));
            i->setSrc(1, bld.loadImm(NULL, ~((1 << imm0.reg.data.u32) - 1)));
         }
         break;
      case OP_MUL:
         int muls;
         if (isFloatType(si->dType))
            return false;
         if (si->src(1).getImmediate(imm1))
            muls = 1;
         else if (si->src(0).getImmediate(imm1))
            muls = 0;
         else
            return false;

         bld.setPosition(i, false);
         i->op = OP_MUL;
         i->setSrc(0, si->getSrc(!muls));
         i->setSrc(1, bld.loadImm(NULL, imm1.reg.data.u32 << imm0.reg.data.u32));
         break;
      case OP_SUB:
      case OP_ADD:
         int adds;
         if (isFloatType(si->dType))
            return false;
         if (si->op != OP_SUB && si->src(0).getImmediate(imm1))
            adds = 0;
         else if (si->src(1).getImmediate(imm1))
            adds = 1;
         else
            return false;
         if (si->src(!adds).mod != Modifier(0))
            return false;
         // SHL(ADD(x, y), z) = ADD(SHL(x, z), SHL(y, z))

         // This is more operations, but if one of x, y is an immediate, then
         // we can get a situation where (a) we can use ISCADD, or (b)
         // propagate the add bit into an indirect load.
         bld.setPosition(i, false);
         i->op = si->op;
         i->setSrc(adds, bld.loadImm(NULL, imm1.reg.data.u32 << imm0.reg.data.u32));
         i->setSrc(!adds, bld.mkOp2v(OP_SHL, i->dType,
                                     bld.getSSA(i->def(0).getSize(), i->def(0).getFile()),
                                     si->getSrc(!adds),
                                     bld.mkImm(imm0.reg.data.u32)));
         break;
      default:
         return false;
      }
   }
      break;

   case OP_ABS:
   case OP_NEG:
   case OP_SAT:
   case OP_LG2:
   case OP_RCP:
   case OP_SQRT:
   case OP_RSQ:
   case OP_PRESIN:
   case OP_SIN:
   case OP_COS:
   case OP_PREEX2:
   case OP_EX2:
      unary(i, imm0);
      break;
   case OP_BFIND: {
      int32_t res;
      switch (i->dType) {
      case TYPE_S32: res = util_last_bit_signed(imm0.reg.data.s32) - 1; break;
      case TYPE_U32: res = util_last_bit(imm0.reg.data.u32) - 1; break;
      default:
         return false;
      }
      if (i->subOp == NV50_IR_SUBOP_BFIND_SAMT && res >= 0)
         res = 31 - res;
      bld.setPosition(i, false); /* make sure bld is init'ed */
      i->setSrc(0, bld.mkImm(res));
      i->setSrc(1, NULL);
      i->op = OP_MOV;
      i->subOp = 0;
      break;
   }
   case OP_POPCNT: {
      // Only deal with 1-arg POPCNT here
      if (i->srcExists(1))
         break;
      uint32_t res = util_bitcount(imm0.reg.data.u32);
      i->setSrc(0, new_ImmediateValue(i->bb->getProgram(), res));
      i->setSrc(1, NULL);
      i->op = OP_MOV;
      break;
   }
   case OP_CVT: {
      Storage res;

      // TODO: handle 64-bit values properly
      if (typeSizeof(i->dType) == 8 || typeSizeof(i->sType) == 8)
         return false;

      // TODO: handle single byte/word extractions
      if (i->subOp)
         return false;

      bld.setPosition(i, true); /* make sure bld is init'ed */

#define CASE(type, dst, fmin, fmax, imin, imax, umin, umax) \
   case type: \
      switch (i->sType) { \
      case TYPE_F64: \
         res.data.dst = util_iround(i->saturate ? \
                                    CLAMP(imm0.reg.data.f64, fmin, fmax) : \
                                    imm0.reg.data.f64); \
         break; \
      case TYPE_F32: \
         res.data.dst = util_iround(i->saturate ? \
                                    CLAMP(imm0.reg.data.f32, fmin, fmax) : \
                                    imm0.reg.data.f32); \
         break; \
      case TYPE_S32: \
         res.data.dst = i->saturate ? \
                        CLAMP(imm0.reg.data.s32, imin, imax) : \
                        imm0.reg.data.s32; \
         break; \
      case TYPE_U32: \
         res.data.dst = i->saturate ? \
                        CLAMP(imm0.reg.data.u32, umin, umax) : \
                        imm0.reg.data.u32; \
         break; \
      case TYPE_S16: \
         res.data.dst = i->saturate ? \
                        CLAMP(imm0.reg.data.s16, imin, imax) : \
                        imm0.reg.data.s16; \
         break; \
      case TYPE_U16: \
         res.data.dst = i->saturate ? \
                        CLAMP(imm0.reg.data.u16, umin, umax) : \
                        imm0.reg.data.u16; \
         break; \
      default: return false; \
      } \
      i->setSrc(0, bld.mkImm(res.data.dst)); \
      break

      switch(i->dType) {
      CASE(TYPE_U16, u16, 0, UINT16_MAX, 0, UINT16_MAX, 0, UINT16_MAX);
      CASE(TYPE_S16, s16, INT16_MIN, INT16_MAX, INT16_MIN, INT16_MAX, 0, INT16_MAX);
      CASE(TYPE_U32, u32, 0, UINT32_MAX, 0, INT32_MAX, 0, UINT32_MAX);
      CASE(TYPE_S32, s32, INT32_MIN, INT32_MAX, INT32_MIN, INT32_MAX, 0, INT32_MAX);
      case TYPE_F32:
         switch (i->sType) {
         case TYPE_F64:
            res.data.f32 = i->saturate ?
               CLAMP(imm0.reg.data.f64, 0.0f, 1.0f) :
               imm0.reg.data.f64;
            break;
         case TYPE_F32:
            res.data.f32 = i->saturate ?
               CLAMP(imm0.reg.data.f32, 0.0f, 1.0f) :
               imm0.reg.data.f32;
            break;
         case TYPE_U16: res.data.f32 = (float) imm0.reg.data.u16; break;
         case TYPE_U32: res.data.f32 = (float) imm0.reg.data.u32; break;
         case TYPE_S16: res.data.f32 = (float) imm0.reg.data.s16; break;
         case TYPE_S32: res.data.f32 = (float) imm0.reg.data.s32; break;
         default:
            return false;
         }
         i->setSrc(0, bld.mkImm(res.data.f32));
         break;
      case TYPE_F64:
         switch (i->sType) {
         case TYPE_F64:
            res.data.f64 = i->saturate ?
               CLAMP(imm0.reg.data.f64, 0.0f, 1.0f) :
               imm0.reg.data.f64;
            break;
         case TYPE_F32:
            res.data.f64 = i->saturate ?
               CLAMP(imm0.reg.data.f32, 0.0f, 1.0f) :
               imm0.reg.data.f32;
            break;
         case TYPE_U16: res.data.f64 = (double) imm0.reg.data.u16; break;
         case TYPE_U32: res.data.f64 = (double) imm0.reg.data.u32; break;
         case TYPE_S16: res.data.f64 = (double) imm0.reg.data.s16; break;
         case TYPE_S32: res.data.f64 = (double) imm0.reg.data.s32; break;
         default:
            return false;
         }
         i->setSrc(0, bld.mkImm(res.data.f64));
         break;
      default:
         return false;
      }
#undef CASE

      i->setType(i->dType); /* Remove i->sType, which we don't need anymore */
      i->op = OP_MOV;
      i->saturate = 0;
      i->src(0).mod = Modifier(0); /* Clear the already applied modifier */
      break;
   }
   default:
      return false;
   }

   // This can get left behind some of the optimizations which simplify
   // saturatable values.
   if (newi->op == OP_MOV && newi->saturate) {
      ImmediateValue tmp;
      newi->saturate = 0;
      newi->op = OP_SAT;
      if (newi->src(0).getImmediate(tmp))
         unary(newi, tmp);
   }

   if (newi->op != op)
      foldCount++;
   return deleted;
}

// =============================================================================

// Merge modifier operations (ABS, NEG, NOT) into ValueRefs where allowed.
class ModifierFolding : public Pass
{
private:
   virtual bool visit(BasicBlock *);
};

bool
ModifierFolding::visit(BasicBlock *bb)
{
   const Target *target = prog->getTarget();

   Instruction *i, *next, *mi;
   Modifier mod;

   for (i = bb->getEntry(); i; i = next) {
      next = i->next;

      if (0 && i->op == OP_SUB) {
         // turn "sub" into "add neg" (do we really want this ?)
         i->op = OP_ADD;
         i->src(0).mod = i->src(0).mod ^ Modifier(NV50_IR_MOD_NEG);
      }

      for (int s = 0; s < 3 && i->srcExists(s); ++s) {
         mi = i->getSrc(s)->getInsn();
         if (!mi ||
             mi->predSrc >= 0 || mi->getDef(0)->refCount() > 8)
            continue;
         if (i->sType == TYPE_U32 && mi->dType == TYPE_S32) {
            if ((i->op != OP_ADD &&
                 i->op != OP_MUL) ||
                (mi->op != OP_ABS &&
                 mi->op != OP_NEG))
               continue;
         } else
         if (i->sType != mi->dType) {
            continue;
         }
         if ((mod = Modifier(mi->op)) == Modifier(0))
            continue;
         mod *= mi->src(0).mod;

         if ((i->op == OP_ABS) || i->src(s).mod.abs()) {
            // abs neg [abs] = abs
            mod = mod & Modifier(~(NV50_IR_MOD_NEG | NV50_IR_MOD_ABS));
         } else
         if ((i->op == OP_NEG) && mod.neg()) {
            assert(s == 0);
            // neg as both opcode and modifier on same insn is prohibited
            // neg neg abs = abs, neg neg = identity
            mod = mod & Modifier(~NV50_IR_MOD_NEG);
            i->op = mod.getOp();
            mod = mod & Modifier(~NV50_IR_MOD_ABS);
            if (mod == Modifier(0))
               i->op = OP_MOV;
         }

         if (target->isModSupported(i, s, mod)) {
            i->setSrc(s, mi->getSrc(0));
            i->src(s).mod *= mod;
         }
      }

      if (i->op == OP_SAT) {
         mi = i->getSrc(0)->getInsn();
         if (mi &&
             mi->getDef(0)->refCount() <= 1 && target->isSatSupported(mi)) {
            mi->saturate = 1;
            mi->setDef(0, i->getDef(0));
            delete_Instruction(prog, i);
         }
      }
   }

   return true;
}

// =============================================================================

// MUL + ADD -> MAD/FMA
// MIN/MAX(a, a) -> a, etc.
// SLCT(a, b, const) -> cc(const) ? a : b
// RCP(RCP(a)) -> a
// MUL(MUL(a, b), const) -> MUL_Xconst(a, b)
// EXTBF(RDSV(COMBINED_TID)) -> RDSV(TID)
class AlgebraicOpt : public Pass
{
private:
   virtual bool visit(BasicBlock *);

   void handleABS(Instruction *);
   bool handleADD(Instruction *);
   bool tryADDToMADOrSAD(Instruction *, operation toOp);
   void handleMINMAX(Instruction *);
   void handleRCP(Instruction *);
   void handleSLCT(Instruction *);
   void handleLOGOP(Instruction *);
   void handleCVT_NEG(Instruction *);
   void handleCVT_CVT(Instruction *);
   void handleCVT_EXTBF(Instruction *);
   void handleSUCLAMP(Instruction *);
   void handleNEG(Instruction *);
   void handleEXTBF_RDSV(Instruction *);

   BuildUtil bld;
};

void
AlgebraicOpt::handleABS(Instruction *abs)
{
   Instruction *sub = abs->getSrc(0)->getInsn();
   DataType ty;
   if (!sub ||
       !prog->getTarget()->isOpSupported(OP_SAD, abs->dType))
      return;
   // expect not to have mods yet, if we do, bail
   if (sub->src(0).mod || sub->src(1).mod)
      return;
   // hidden conversion ?
   ty = intTypeToSigned(sub->dType);
   if (abs->dType != abs->sType || ty != abs->sType)
      return;

   if ((sub->op != OP_ADD && sub->op != OP_SUB) ||
       sub->src(0).getFile() != FILE_GPR || sub->src(0).mod ||
       sub->src(1).getFile() != FILE_GPR || sub->src(1).mod)
         return;

   Value *src0 = sub->getSrc(0);
   Value *src1 = sub->getSrc(1);

   if (sub->op == OP_ADD) {
      Instruction *neg = sub->getSrc(1)->getInsn();
      if (neg && neg->op != OP_NEG) {
         neg = sub->getSrc(0)->getInsn();
         src0 = sub->getSrc(1);
      }
      if (!neg || neg->op != OP_NEG ||
          neg->dType != neg->sType || neg->sType != ty)
         return;
      src1 = neg->getSrc(0);
   }

   // found ABS(SUB))
   abs->moveSources(1, 2); // move sources >=1 up by 2
   abs->op = OP_SAD;
   abs->setType(sub->dType);
   abs->setSrc(0, src0);
   abs->setSrc(1, src1);
   bld.setPosition(abs, false);
   abs->setSrc(2, bld.loadImm(bld.getSSA(typeSizeof(ty)), 0));
}

bool
AlgebraicOpt::handleADD(Instruction *add)
{
   Value *src0 = add->getSrc(0);
   Value *src1 = add->getSrc(1);

   if (src0->reg.file != FILE_GPR || src1->reg.file != FILE_GPR)
      return false;

   bool changed = false;
   // we can't optimize to MAD if the add is precise
   if (!add->precise && prog->getTarget()->isOpSupported(OP_MAD, add->dType))
      changed = tryADDToMADOrSAD(add, OP_MAD);
   if (!changed && prog->getTarget()->isOpSupported(OP_SAD, add->dType))
      changed = tryADDToMADOrSAD(add, OP_SAD);
   return changed;
}

// ADD(SAD(a,b,0), c) -> SAD(a,b,c)
// ADD(MUL(a,b), c) -> MAD(a,b,c)
bool
AlgebraicOpt::tryADDToMADOrSAD(Instruction *add, operation toOp)
{
   Value *src0 = add->getSrc(0);
   Value *src1 = add->getSrc(1);
   Value *src;
   int s;
   const operation srcOp = toOp == OP_SAD ? OP_SAD : OP_MUL;
   const Modifier modBad = Modifier(~((toOp == OP_MAD) ? NV50_IR_MOD_NEG : 0));
   Modifier mod[4];

   if (src0->refCount() == 1 &&
       src0->getUniqueInsn() && src0->getUniqueInsn()->op == srcOp)
      s = 0;
   else
   if (src1->refCount() == 1 &&
       src1->getUniqueInsn() && src1->getUniqueInsn()->op == srcOp)
      s = 1;
   else
      return false;

   src = add->getSrc(s);

   if (src->getUniqueInsn() && src->getUniqueInsn()->bb != add->bb)
      return false;

   // Base port 612 (uam patch 14): a zero-wins (dnz) MUL fuses too on Maxwell, whose FFMA has the same FMZ mode (the MAD
   // keeps dnz, and drops the ADD's ftz: FMZ flushes denormals as well, and the two in one field is no encoding). Older
   // chips keep the MUL and the ADD apart, as before.
   if (src->getInsn()->saturate || src->getInsn()->postFactor ||
       (src->getInsn()->dnz && prog->getTarget()->getChipset() < NVISA_GM107_CHIPSET) || src->getInsn()->precise)
      return false;

   if (toOp == OP_SAD) {
      ImmediateValue imm;
      if (!src->getInsn()->src(2).getImmediate(imm))
         return false;
      if (!imm.isInteger(0))
         return false;
   }

   if (typeSizeof(add->dType) != typeSizeof(src->getInsn()->dType) ||
       isFloatType(add->dType) != isFloatType(src->getInsn()->dType))
      return false;

   mod[0] = add->src(0).mod;
   mod[1] = add->src(1).mod;
   mod[2] = src->getUniqueInsn()->src(0).mod;
   mod[3] = src->getUniqueInsn()->src(1).mod;

   if (((mod[0] | mod[1]) | (mod[2] | mod[3])) & modBad)
      return false;

   add->op = toOp;
   add->subOp = src->getInsn()->subOp; // potentially mul-high
   add->dnz = src->getInsn()->dnz;
   if (add->dnz)
      add->ftz = 0;  // base port 612 (uam patch 14): FMZ in its place
   add->dType = src->getInsn()->dType; // sign matters for imad hi
   add->sType = src->getInsn()->sType;

   add->setSrc(2, add->src(s ? 0 : 1));

   add->setSrc(0, src->getInsn()->getSrc(0));
   add->src(0).mod = mod[2] ^ mod[s];
   add->setSrc(1, src->getInsn()->getSrc(1));
   add->src(1).mod = mod[3];

   return true;
}

void
AlgebraicOpt::handleMINMAX(Instruction *minmax)
{
   Value *src0 = minmax->getSrc(0);
   Value *src1 = minmax->getSrc(1);

   if (src0 != src1 || src0->reg.file != FILE_GPR)
      return;
   if (minmax->src(0).mod == minmax->src(1).mod) {
      if (minmax->def(0).mayReplace(minmax->src(0))) {
         minmax->def(0).replace(minmax->src(0), false);
         delete_Instruction(prog, minmax);
      } else {
         minmax->op = OP_CVT;
         minmax->setSrc(1, NULL);
      }
   } else {
      // TODO:
      // min(x, -x) = -abs(x)
      // min(x, -abs(x)) = -abs(x)
      // min(x, abs(x)) = x
      // max(x, -abs(x)) = x
      // max(x, abs(x)) = abs(x)
      // max(x, -x) = abs(x)
   }
}

// rcp(rcp(a)) = a
// rcp(sqrt(a)) = rsq(a)
void
AlgebraicOpt::handleRCP(Instruction *rcp)
{
   Instruction *si = rcp->getSrc(0)->getUniqueInsn();

   if (!si)
      return;

   if (si->op == OP_RCP) {
      Modifier mod = rcp->src(0).mod * si->src(0).mod;
      rcp->op = mod.getOp();
      rcp->setSrc(0, si->getSrc(0));
   } else if (si->op == OP_SQRT) {
      rcp->op = OP_RSQ;
      rcp->setSrc(0, si->getSrc(0));
      rcp->src(0).mod = rcp->src(0).mod * si->src(0).mod;
   }
}

void
AlgebraicOpt::handleSLCT(Instruction *slct)
{
   if (slct->getSrc(2)->reg.file == FILE_IMMEDIATE) {
      if (slct->getSrc(2)->asImm()->compare(slct->asCmp()->setCond, 0.0f))
         slct->setSrc(0, slct->getSrc(1));
   } else
   if (slct->getSrc(0) != slct->getSrc(1)) {
      return;
   }
   slct->op = OP_MOV;
   slct->setSrc(1, NULL);
   slct->setSrc(2, NULL);
}

void
AlgebraicOpt::handleLOGOP(Instruction *logop)
{
   Value *src0 = logop->getSrc(0);
   Value *src1 = logop->getSrc(1);

   if (src0->reg.file != FILE_GPR || src1->reg.file != FILE_GPR)
      return;

   if (src0 == src1) {
      if ((logop->op == OP_AND || logop->op == OP_OR) &&
          logop->def(0).mayReplace(logop->src(0))) {
         logop->def(0).replace(logop->src(0), false);
         delete_Instruction(prog, logop);
      }
   } else {
      // try AND(SET, SET) -> SET_AND(SET)
      Instruction *set0 = src0->getInsn();
      Instruction *set1 = src1->getInsn();

      if (!set0 || set0->fixed || !set1 || set1->fixed)
         return;
      if (set1->op != OP_SET) {
         Instruction *xchg = set0;
         set0 = set1;
         set1 = xchg;
         if (set1->op != OP_SET)
            return;
      }
      operation redOp = (logop->op == OP_AND ? OP_SET_AND :
                         logop->op == OP_XOR ? OP_SET_XOR : OP_SET_OR);
      if (!prog->getTarget()->isOpSupported(redOp, set1->sType))
         return;
      if (set0->op != OP_SET &&
          set0->op != OP_SET_AND &&
          set0->op != OP_SET_OR &&
          set0->op != OP_SET_XOR)
         return;
      if (set0->getDef(0)->refCount() > 1 &&
          set1->getDef(0)->refCount() > 1)
         return;
      if (set0->getPredicate() || set1->getPredicate())
         return;
      // check that they don't source each other
      for (int s = 0; s < 2; ++s)
         if (set0->getSrc(s) == set1->getDef(0) ||
             set1->getSrc(s) == set0->getDef(0))
            return;

      set0 = cloneForward(func, set0);
      set1 = cloneShallow(func, set1);
      logop->bb->insertAfter(logop, set1);
      logop->bb->insertAfter(logop, set0);

      set0->dType = TYPE_U8;
      set0->getDef(0)->reg.file = FILE_PREDICATE;
      set0->getDef(0)->reg.size = 1;
      set1->setSrc(2, set0->getDef(0));
      set1->op = redOp;
      set1->setDef(0, logop->getDef(0));
      delete_Instruction(prog, logop);
   }
}

// F2I(NEG(SET with result 1.0f/0.0f)) -> SET with result -1/0
// nv50:
//  F2I(NEG(I2F(ABS(SET))))
void
AlgebraicOpt::handleCVT_NEG(Instruction *cvt)
{
   Instruction *insn = cvt->getSrc(0)->getInsn();
   if (cvt->sType != TYPE_F32 ||
       cvt->dType != TYPE_S32 || cvt->src(0).mod != Modifier(0))
      return;
   if (!insn || insn->op != OP_NEG || insn->dType != TYPE_F32)
      return;
   if (insn->src(0).mod != Modifier(0))
      return;
   insn = insn->getSrc(0)->getInsn();

   // check for nv50 SET(-1,0) -> SET(1.0f/0.0f) chain and nvc0's f32 SET
   if (insn && insn->op == OP_CVT &&
       insn->dType == TYPE_F32 &&
       insn->sType == TYPE_S32) {
      insn = insn->getSrc(0)->getInsn();
      if (!insn || insn->op != OP_ABS || insn->sType != TYPE_S32 ||
          insn->src(0).mod)
         return;
      insn = insn->getSrc(0)->getInsn();
      if (!insn || insn->op != OP_SET || insn->dType != TYPE_U32)
         return;
   } else
   if (!insn || insn->op != OP_SET || insn->dType != TYPE_F32) {
      return;
   }

   Instruction *bset = cloneShallow(func, insn);
   bset->dType = TYPE_U32;
   bset->setDef(0, cvt->getDef(0));
   cvt->bb->insertAfter(cvt, bset);
   delete_Instruction(prog, cvt);
}

// F2I(TRUNC) and so on can be expressed as a single CVT. If the earlier CVT
// does a type conversion, this becomes trickier as there might be range
// changes/etc. We could handle those in theory as long as the range was being
// reduced or kept the same.
void
AlgebraicOpt::handleCVT_CVT(Instruction *cvt)
{
   Instruction *insn = cvt->getSrc(0)->getInsn();

   if (!insn ||
       insn->saturate ||
       insn->subOp ||
       insn->dType != insn->sType ||
       insn->dType != cvt->sType)
      return;

   RoundMode rnd = insn->rnd;
   switch (insn->op) {
   case OP_CEIL:
      rnd = ROUND_PI;
      break;
   case OP_FLOOR:
      rnd = ROUND_MI;
      break;
   case OP_TRUNC:
      rnd = ROUND_ZI;
      break;
   case OP_CVT:
      break;
   default:
      return;
   }

   if (!isFloatType(cvt->dType) || !isFloatType(insn->sType))
      rnd = (RoundMode)(rnd & 3);

   cvt->rnd = rnd;
   cvt->setSrc(0, insn->getSrc(0));
   cvt->src(0).mod *= insn->src(0).mod;
   cvt->sType = insn->sType;
}

// Some shaders extract packed bytes out of words and convert them to
// e.g. float. The Fermi+ CVT instruction can extract those directly, as can
// nv50 for word sizes.
//
// CVT(EXTBF(x, byte/word))
// CVT(AND(bytemask, x))
// CVT(AND(bytemask, SHR(x, 8/16/24)))
// CVT(SHR(x, 16/24))
void
AlgebraicOpt::handleCVT_EXTBF(Instruction *cvt)
{
   Instruction *insn = cvt->getSrc(0)->getInsn();
   ImmediateValue imm;
   Value *arg = NULL;
   unsigned width, offset;
   if ((cvt->sType != TYPE_U32 && cvt->sType != TYPE_S32) || !insn)
      return;
   if (insn->op == OP_EXTBF && insn->src(1).getImmediate(imm)) {
      width = (imm.reg.data.u32 >> 8) & 0xff;
      offset = imm.reg.data.u32 & 0xff;
      arg = insn->getSrc(0);

      if (width != 8 && width != 16)
         return;
      if (width == 8 && offset & 0x7)
         return;
      if (width == 16 && offset & 0xf)
         return;
   } else if (insn->op == OP_AND) {
      int s;
      if (insn->src(0).getImmediate(imm))
         s = 0;
      else if (insn->src(1).getImmediate(imm))
         s = 1;
      else
         return;

      if (imm.reg.data.u32 == 0xff)
         width = 8;
      else if (imm.reg.data.u32 == 0xffff)
         width = 16;
      else
         return;

      arg = insn->getSrc(!s);
      Instruction *shift = arg->getInsn();
      offset = 0;
      if (shift && shift->op == OP_SHR &&
          shift->sType == cvt->sType &&
          shift->src(1).getImmediate(imm) &&
          ((width == 8 && (imm.reg.data.u32 & 0x7) == 0) ||
           (width == 16 && (imm.reg.data.u32 & 0xf) == 0))) {
         arg = shift->getSrc(0);
         offset = imm.reg.data.u32;
      }
      // We just AND'd the high bits away, which means this is effectively an
      // unsigned value.
      cvt->sType = TYPE_U32;
   } else if (insn->op == OP_SHR &&
              insn->sType == cvt->sType &&
              insn->src(1).getImmediate(imm)) {
      arg = insn->getSrc(0);
      if (imm.reg.data.u32 == 24) {
         width = 8;
         offset = 24;
      } else if (imm.reg.data.u32 == 16) {
         width = 16;
         offset = 16;
      } else {
         return;
      }
   }

   if (!arg)
      return;

   // Irrespective of what came earlier, we can undo a shift on the argument
   // by adjusting the offset.
   Instruction *shift = arg->getInsn();
   if (shift && shift->op == OP_SHL &&
       shift->src(1).getImmediate(imm) &&
       ((width == 8 && (imm.reg.data.u32 & 0x7) == 0) ||
        (width == 16 && (imm.reg.data.u32 & 0xf) == 0)) &&
       imm.reg.data.u32 <= offset) {
      arg = shift->getSrc(0);
      offset -= imm.reg.data.u32;
   }

   // The unpackSnorm lowering still leaves a few shifts behind, but it's too
   // annoying to detect them.

   if (width == 8) {
      cvt->sType = cvt->sType == TYPE_U32 ? TYPE_U8 : TYPE_S8;
   } else {
      assert(width == 16);
      cvt->sType = cvt->sType == TYPE_U32 ? TYPE_U16 : TYPE_S16;
   }
   cvt->setSrc(0, arg);
   cvt->subOp = offset >> 3;
}

// SUCLAMP dst, (ADD b imm), k, 0 -> SUCLAMP dst, b, k, imm (if imm fits s6)
void
AlgebraicOpt::handleSUCLAMP(Instruction *insn)
{
   ImmediateValue imm;
   int32_t val = insn->getSrc(2)->asImm()->reg.data.s32;
   int s;
   Instruction *add;

   assert(insn->srcExists(0) && insn->src(0).getFile() == FILE_GPR);

   // look for ADD (TODO: only count references by non-SUCLAMP)
   if (insn->getSrc(0)->refCount() > 1)
      return;
   add = insn->getSrc(0)->getInsn();
   if (!add || add->op != OP_ADD ||
       (add->dType != TYPE_U32 &&
        add->dType != TYPE_S32))
      return;

   // look for immediate
   for (s = 0; s < 2; ++s)
      if (add->src(s).getImmediate(imm))
         break;
   if (s >= 2)
      return;
   s = s ? 0 : 1;
   // determine if immediate fits
   val += imm.reg.data.s32;
   if (val > 31 || val < -32)
      return;
   // determine if other addend fits
   if (add->src(s).getFile() != FILE_GPR || add->src(s).mod != Modifier(0))
      return;

   bld.setPosition(insn, false); // make sure bld is init'ed
   // replace sources
   insn->setSrc(2, bld.mkImm(val));
   insn->setSrc(0, add->getSrc(s));
}

// NEG(AND(SET, 1)) -> SET
void
AlgebraicOpt::handleNEG(Instruction *i) {
   Instruction *src = i->getSrc(0)->getInsn();
   ImmediateValue imm;
   int b;

   if (isFloatType(i->sType) || !src || src->op != OP_AND)
      return;

   if (src->src(0).getImmediate(imm))
      b = 1;
   else if (src->src(1).getImmediate(imm))
      b = 0;
   else
      return;

   if (!imm.isInteger(1))
      return;

   Instruction *set = src->getSrc(b)->getInsn();
   if ((set->op == OP_SET || set->op == OP_SET_AND ||
       set->op == OP_SET_OR || set->op == OP_SET_XOR) &&
       !isFloatType(set->dType)) {
      i->def(0).replace(set->getDef(0), false);
   }
}

// EXTBF(RDSV(COMBINED_TID)) -> RDSV(TID)
void
AlgebraicOpt::handleEXTBF_RDSV(Instruction *i)
{
   Instruction *rdsv = i->getSrc(0)->getUniqueInsn();
   if (rdsv->op != OP_RDSV ||
       rdsv->getSrc(0)->asSym()->reg.data.sv.sv != SV_COMBINED_TID)
      return;
   // Avoid creating more RDSV instructions
   if (rdsv->getDef(0)->refCount() > 1)
      return;

   ImmediateValue imm;
   if (!i->src(1).getImmediate(imm))
      return;

   int index;
   if (imm.isInteger(0x1000))
      index = 0;
   else
   if (imm.isInteger(0x0a10))
      index = 1;
   else
   if (imm.isInteger(0x061a))
      index = 2;
   else
      return;

   bld.setPosition(i, false);

   i->op = OP_RDSV;
   i->setSrc(0, bld.mkSysVal(SV_TID, index));
   i->setSrc(1, NULL);
}

bool
AlgebraicOpt::visit(BasicBlock *bb)
{
   Instruction *next;
   for (Instruction *i = bb->getEntry(); i; i = next) {
      next = i->next;
      switch (i->op) {
      case OP_ABS:
         handleABS(i);
         break;
      case OP_ADD:
         handleADD(i);
         break;
      case OP_RCP:
         handleRCP(i);
         break;
      case OP_MIN:
      case OP_MAX:
         handleMINMAX(i);
         break;
      case OP_SLCT:
         handleSLCT(i);
         break;
      case OP_AND:
      case OP_OR:
      case OP_XOR:
         handleLOGOP(i);
         break;
      case OP_CVT:
         handleCVT_NEG(i);
         handleCVT_CVT(i);
         if (prog->getTarget()->isOpSupported(OP_EXTBF, TYPE_U32))
             handleCVT_EXTBF(i);
         break;
      case OP_SUCLAMP:
         handleSUCLAMP(i);
         break;
      case OP_NEG:
         handleNEG(i);
         break;
      case OP_EXTBF:
         handleEXTBF_RDSV(i);
         break;
      default:
         break;
      }
   }

   return true;
}

// =============================================================================

// ADD(SHL(a, b), c) -> SHLADD(a, b, c)
// MUL(a, b) -> a few XMADs
// MAD/FMA(a, b, c) -> a few XMADs
class LateAlgebraicOpt : public Pass
{
private:
   virtual bool visit(Instruction *);

   void handleADD(Instruction *);
   void handleMULMAD(Instruction *);
   bool tryADDToSHLADD(Instruction *);

   BuildUtil bld;
};

void
LateAlgebraicOpt::handleADD(Instruction *add)
{
   Value *src0 = add->getSrc(0);
   Value *src1 = add->getSrc(1);

   if (src0->reg.file != FILE_GPR || src1->reg.file != FILE_GPR)
      return;

   if (prog->getTarget()->isOpSupported(OP_SHLADD, add->dType))
      tryADDToSHLADD(add);
}

// ADD(SHL(a, b), c) -> SHLADD(a, b, c)
bool
LateAlgebraicOpt::tryADDToSHLADD(Instruction *add)
{
   Value *src0 = add->getSrc(0);
   Value *src1 = add->getSrc(1);
   ImmediateValue imm;
   Instruction *shl;
   Value *src;
   int s;

   if (add->saturate || add->usesFlags() || typeSizeof(add->dType) == 8
       || isFloatType(add->dType))
      return false;

   if (src0->getUniqueInsn() && src0->getUniqueInsn()->op == OP_SHL)
      s = 0;
   else
   if (src1->getUniqueInsn() && src1->getUniqueInsn()->op == OP_SHL)
      s = 1;
   else
      return false;

   src = add->getSrc(s);
   shl = src->getUniqueInsn();

   if (shl->bb != add->bb || shl->usesFlags() || shl->subOp || shl->src(0).mod)
      return false;

   if (!shl->src(1).getImmediate(imm))
      return false;

   add->op = OP_SHLADD;
   add->setSrc(2, add->src(!s));
   // SHL can't have any modifiers, but the ADD source may have had
   // one. Preserve it.
   add->setSrc(0, shl->getSrc(0));
   if (s == 1)
      add->src(0).mod = add->src(1).mod;
   add->setSrc(1, new_ImmediateValue(shl->bb->getProgram(), imm.reg.data.u32));
   add->src(1).mod = Modifier(0);

   return true;
}

// MUL(a, b) -> a few XMADs
// MAD/FMA(a, b, c) -> a few XMADs
void
LateAlgebraicOpt::handleMULMAD(Instruction *i)
{
   // TODO: handle NV50_IR_SUBOP_MUL_HIGH
   if (!prog->getTarget()->isOpSupported(OP_XMAD, TYPE_U32))
      return;
   if (isFloatType(i->dType) || typeSizeof(i->dType) != 4)
      return;
   if (i->subOp || i->usesFlags() || i->flagsDef >= 0)
      return;

   assert(!i->src(0).mod);
   assert(!i->src(1).mod);
   assert(i->op == OP_MUL ? 1 : !i->src(2).mod);

   bld.setPosition(i, false);

   Value *a = i->getSrc(0);
   Value *b = i->getSrc(1);
   Value *c = i->op == OP_MUL ? bld.mkImm(0) : i->getSrc(2);

   Value *tmp0 = bld.getSSA();
   Value *tmp1 = bld.getSSA();

   Instruction *insn = bld.mkOp3(OP_XMAD, TYPE_U32, tmp0, b, a, c);
   insn->setPredicate(i->cc, i->getPredicate());

   insn = bld.mkOp3(OP_XMAD, TYPE_U32, tmp1, b, a, bld.mkImm(0));
   insn->setPredicate(i->cc, i->getPredicate());
   insn->subOp = NV50_IR_SUBOP_XMAD_MRG | NV50_IR_SUBOP_XMAD_H1(1);

   Value *pred = i->getPredicate();
   i->setPredicate(i->cc, NULL);

   i->op = OP_XMAD;
   i->setSrc(0, b);
   i->setSrc(1, tmp1);
   i->setSrc(2, tmp0);
   i->subOp = NV50_IR_SUBOP_XMAD_PSL | NV50_IR_SUBOP_XMAD_CBCC;
   i->subOp |= NV50_IR_SUBOP_XMAD_H1(0) | NV50_IR_SUBOP_XMAD_H1(1);

   i->setPredicate(i->cc, pred);
}

bool
LateAlgebraicOpt::visit(Instruction *i)
{
   switch (i->op) {
   case OP_ADD:
      handleADD(i);
      break;
   case OP_MUL:
   case OP_MAD:
   case OP_FMA:
      handleMULMAD(i);
      break;
   default:
      break;
   }

   return true;
}

// =============================================================================

// banjo-nx (2026-10-18): which of banjo-nx's passes run (nv50_ir_set_banjo_flags; uam_api's setBanjoFlags, the
// uam tool's UAM_BANJO_FLAGS): 1 PermuteOpt (PRMT), 2 GlobalOffsetFold, 4 ShlAddDistribute, 8 the fragment input
// interpolation cache (nv50_ir_from_tgsi.cpp), 16 choose per fragment shader whether 8 and 32 pay
// (DekoCompiler::CompileBest), 32 DomCSE (value numbering over the dominator tree), 64 DomCSE only for the costly
// operations, 128 DomCSE keeps interpolations (equivalent, not replaced), 256 UniformJoins (no SSY / SYNC around a
// branch on constant buffer values), 512 TexCluster (texture fetches early in their block), 1024 (2026-10-20) a uvec4 of
// storage buffer 15 as one 128-bit load (nv50_ir_from_tgsi.cpp handleLOAD). 1471 by default (all but 64 and 512).
// dmc_devil-nx (e3cbf45e; renut-ultimate's banjo_renut_tuning.cpp Deko3DUamFlags, every one off): 1048576 a GM107 write or
// read with no consumer in its block on the shared barrier 5 (nv50_ir_emit_gm107.cpp insertBarriers), 2097152 PRMT's
// latency 6 (nv50_ir_target_gm107.cpp getLatency), 4194304 a phi uniform where its block is reached only through
// uniform branches (UniformJoins below, with 256), 8388608 the register rescue from 40 registers with DomCSE's costly-only
// form (DekoCompiler::TryRescue, with 2048).
// pgr3-nx (2026-12-15, uam patch 16; each on unless its flag is set): 1073741824 GlobalOffsetFold also through the address
// mask and sums of the bound vertex fetch (stripConstant), 2147483648 ConversionFold.
// pgr3-nx (2026-12-15, uam patch 18; on unless its flag is set): 16777216 PostRASchedule.
static unsigned banjoFlags = 1471;
} // namespace nv50_ir
extern "C" void nv50_ir_set_banjo_flags(unsigned flags) { nv50_ir::banjoFlags = flags; }
extern "C" unsigned nv50_ir_get_banjo_flags() { return nv50_ir::banjoFlags; }
// Port 794 (renut-ultimate, 2026-12-15): a second word of switches, every bit of the first being taken. 1: dFdy as Mesa had it,
// times STATE_FB_WPOS_Y_TRANSFORM (uam patch 17 undone; st_glsl_to_tgsi.cpp). 2 (renut-ultimate, 2026-12-18, uam patch 19 undone):
// TEXS and TLDS keep their f32 results under dk_h2op's packs (nv50_ir_lowering_gm107.cpp). 4 (renut-ultimate, 2026-12-18,
// renut_deko3d_uam_final_check = false): the colour-output check after allocation does not fail a compile (nv50_ir.cpp).
// 8 to 512 (ports 1203 and 1204, fh1-nx, 2026-12-26): uam patches 20 to 26 undone, a bit each: 8 the loops that never come back
// (opt_redundant_jumps.cpp), 16 selects test their register, 32 a constant and its negative, 64 the clamp under a saturated
// product, 128 texture sizes, 256 the compare that is never true, 512 aligned addresses. 0 by default; another value has a DKSH cache of its own
// (banjo_renut_deko3d.cpp LoadCache).
// 16384 (port 1941): CompileBest runs every alternative, also one that can only repeat a run it has.
static unsigned g_banjo_flags2 = 0;
extern "C" void nv50_ir_set_banjo_flags2(unsigned flags) { g_banjo_flags2 = flags; }
extern "C" unsigned nv50_ir_get_banjo_flags2() { return g_banjo_flags2; }
// Port 1941 (host code round, 2026-12-28): which of the flags 8 (nv50_ir_from_tgsi.cpp fetchSrc), 32 (DomCSE) and 512 (TexCluster) have
// changed the program of this run of the back end. Each place that changes anything because of its flag says so BEFORE it does; a
// bit that is not set means: without that flag this run would have made the same program (DekoCompiler::ChooseBest). A new use of
// one of the three flags must say so too; UAM_CHECK_REPEATS=1 (the PC tool) finds one that does not.
static unsigned g_banjo_acted = 0;
extern "C" void nv50_ir_banjo_acted_reset() { g_banjo_acted = 0; }
extern "C" void nv50_ir_banjo_acts(unsigned flag) { g_banjo_acted |= flag; }
extern "C" unsigned nv50_ir_banjo_acted() { return g_banjo_acted; }
namespace nv50_ir {

// =============================================================================

// banjo-nx (2026-10-18, banjo-nx's docs/deko3d-shader-optimisations.md): the constant part of a storage buffer
// word index as the load's offset. Renut's vertex fetch reads an element's words as _m0[i], _m0[i + 1u], ... of the
// address window (a storage buffer); NVC0LoweringPass makes each address base64 + (i + k) * 4, a 64-bit add and the
// index arithmetic for every word. As (i << 2) + 4k with the 4k in the load's offset, the words share one address
// (LocalCSE) and each load is ld [address + 4k]. Only an index past 4 GiB could tell the difference (it would wrap):
// out of the buffer either way. MemoryOpt does not merge these loads or stores (combineLd, combineSt): the index is
// 4-byte aligned only, and a merged 64/128-bit access there would fault.
class GlobalOffsetFold : public Pass
{
private:
   virtual bool visit(BasicBlock *);
   bool fold(Instruction *);
   Value *stripConstant(Value *, uint32_t &k, int depth);

   BuildUtil bld;
};

// pgr3-nx (2026-12-15, uam patch 16): the value without the constants added into it (32-bit integers, wrapping: value
// == result + k), or NULL when there is none. The bound vertex fetch's address is base + (index * stride + offset) * 4 +
// the window's start, so an element's words differ only in a constant inside the sum. New instructions go before the
// load (bld's position); a sum with a shift in it is always a SHLADD, so that the words' sums are the same instruction.
Value *
GlobalOffsetFold::stripConstant(Value *v, uint32_t &k, int depth)
{
   Instruction *d = v->reg.file == FILE_GPR ? v->getUniqueInsn() : NULL;
   if (!d || depth > 4 || d->getPredicate() || d->saturate || d->defCount() != 1 || d->flagsDef >= 0 ||
       d->flagsSrc >= 0 || isFloatType(d->dType) || typeSizeof(d->dType) != 4 || v->reg.size != 4)
      return NULL;
   for (int c = 0; d->srcExists(c); ++c)
      if (d->src(c).mod || d->src(c).isIndirect(0))
         return NULL;
   ImmediateValue imm, sh;
   uint32_t inner = 0;
   if (d->op == OP_ADD) {
      for (int c = 0; c < 2; ++c) {
         if (d->src(c).getImmediate(imm) && d->src(c ^ 1).getFile() == FILE_GPR) {
            Value *rest = stripConstant(d->getSrc(c ^ 1), inner, depth + 1);
            k += imm.reg.data.u32 + inner;
            return rest ? rest : d->getSrc(c ^ 1);
         }
      }
      Value *a = stripConstant(d->getSrc(0), inner, depth + 1);
      Value *b = stripConstant(d->getSrc(1), inner, depth + 1);
      if (!a && !b)
         return NULL;
      k += inner;
      a = a ? a : d->getSrc(0);
      b = b ? b : d->getSrc(1);
      for (int c = 0; c < 2; ++c) {
         Value *x = c ? b : a, *y = c ? a : b;
         Instruction *shl = x->reg.file == FILE_GPR ? x->getUniqueInsn() : NULL;
         if (shl && shl->op == OP_SHL && shl->src(1).getImmediate(sh) && sh.reg.data.u32 < 32 && !shl->src(0).mod &&
             shl->src(0).getFile() == FILE_GPR && !shl->getPredicate() &&
             prog->getTarget()->isOpSupported(OP_SHLADD, TYPE_U32))
            return bld.mkOp3v(OP_SHLADD, TYPE_U32, bld.getSSA(), shl->getSrc(0), bld.mkImm(sh.reg.data.u32), y);
      }
      if (a->reg.file != FILE_GPR)
         std::swap(a, b);
      return bld.mkOp2v(OP_ADD, TYPE_U32, bld.getSSA(), a, b);
   }
   if (d->op == OP_SHLADD && d->src(1).getImmediate(sh) && sh.reg.data.u32 < 32 && d->src(0).getFile() == FILE_GPR) {
      const uint32_t s = sh.reg.data.u32;
      if (d->src(2).getImmediate(imm)) {
         Value *a = stripConstant(d->getSrc(0), inner, depth + 1);
         k += imm.reg.data.u32 + (inner << s);
         return bld.mkOp2v(OP_SHL, TYPE_U32, bld.getSSA(), a ? a : d->getSrc(0), bld.mkImm(s));
      }
      uint32_t added = 0;
      Value *a = stripConstant(d->getSrc(0), inner, depth + 1);
      Value *c = stripConstant(d->getSrc(2), added, depth + 1);
      if (!a && !c)
         return NULL;
      k += (inner << s) + added;
      return bld.mkOp3v(OP_SHLADD, TYPE_U32, bld.getSSA(), a ? a : d->getSrc(0), bld.mkImm(s), c ? c : d->getSrc(2));
   }
   if (d->op == OP_SHL && d->src(1).getImmediate(sh) && sh.reg.data.u32 < 32 && d->src(0).getFile() == FILE_GPR) {
      Value *a = stripConstant(d->getSrc(0), inner, depth + 1);
      if (!a)
         return NULL;
      k += inner << sh.reg.data.u32;
      return bld.mkOp2v(OP_SHL, TYPE_U32, bld.getSSA(), a, bld.mkImm(sh.reg.data.u32));
   }
   return NULL;
}

bool
GlobalOffsetFold::fold(Instruction *i)
{
   if (!i->src(0).isIndirect(0) || i->getIndirect(0, 1))
      return false;
   Value *p = i->getIndirect(0, 0);
   Instruction *add = p->getInsn();
   if (!add || add->op != OP_ADD || add->dType != TYPE_U64 || add->getPredicate() || !add->srcExists(1) ||
       add->srcExists(2) || add->src(0).mod || add->src(1).mod)
      return false;
   // the 32-bit offset and the 64-bit buffer address, in either order (LoadPropagation puts a constant buffer
   // address second)
   const int qs = add->getSrc(0)->reg.size == 4 ? 0 : 1;
   Value *q = add->getSrc(qs);
   Value *base = add->getSrc(qs ^ 1);
   if (q->reg.size != 4 || q->reg.file != FILE_GPR || base->reg.size != 8)
      return false;
   Instruction *qi = q->getInsn();
   if (!qi || qi->getPredicate() || qi->defCount() != 1 || typeSizeof(qi->dType) != 4)
      return false;
   ImmediateValue imm;
   Value *rest = NULL;
   int64_t k = 0;
   const bool deep = (banjoFlags & 1073741824u) == 0;  // pgr3-nx (uam patch 16)
   const int ms = deep && qi->op == OP_AND && !qi->src(0).mod && !qi->src(1).mod ?
      (qi->src(1).getImmediate(imm) ? 1 : qi->src(0).getImmediate(imm) ? 0 : -1) : -1;
   if (ms >= 0) {
      // (r + k) & ~(2^n - 1) is (r & ~(2^n - 1)) + k when k is a multiple of 2^n.
      const uint32_t mask = imm.reg.data.u32, low = ~mask;
      uint32_t c = 0;
      if (!mask || (low & (low + 1)) || qi->src(ms ^ 1).getFile() != FILE_GPR)
         return false;
      bld.setPosition(i, false);
      Value *r = stripConstant(qi->getSrc(ms ^ 1), c, 0);
      if (!r || (c & low))
         return false;
      k = int32_t(c);
      rest = bld.mkOp2v(OP_AND, TYPE_U32, bld.getSSA(), r, bld.mkImm(mask));
   } else if (qi->op == OP_ADD && !isFloatType(qi->dType) && !qi->src(0).mod && !qi->src(1).mod &&
       qi->src(1).getImmediate(imm) && qi->src(0).getFile() == FILE_GPR) {
      rest = qi->getSrc(0);
      k = imm.reg.data.s32;
      bld.setPosition(i, false);
   } else if (qi->op == OP_SHL && qi->src(1).getImmediate(imm) && imm.reg.data.u32 < 8 &&
              qi->src(0).getFile() == FILE_GPR) {
      const uint32_t s = imm.reg.data.u32;
      Instruction *inner = qi->getSrc(0)->getInsn();
      ImmediateValue kimm;
      if (!inner || inner->op != OP_ADD || isFloatType(inner->dType) || inner->getPredicate() ||
          typeSizeof(inner->dType) != 4 || inner->src(0).mod || inner->src(1).mod ||
          !inner->src(1).getImmediate(kimm) || inner->src(0).getFile() != FILE_GPR)
         return false;
      k = int64_t(kimm.reg.data.s32) * (int64_t(1) << s);
      bld.setPosition(i, false);
      rest = bld.mkOp2v(OP_SHL, qi->dType, bld.getSSA(), inner->getSrc(0), bld.mkImm(s));
   } else if (qi->op == OP_SHLADD && !qi->src(0).mod && !qi->src(2).mod && qi->src(1).getImmediate(imm) &&
              imm.reg.data.u32 < 8 && qi->src(0).getFile() == FILE_GPR) {
      // (a << s) + k (LateAlgebraicOpt's form of the same)
      ImmediateValue kimm;
      if (!qi->src(2).getImmediate(kimm))
         return false;
      k = kimm.reg.data.s32;
      bld.setPosition(i, false);
      rest = bld.mkOp2v(OP_SHL, qi->dType, bld.getSSA(), qi->getSrc(0), bld.mkImm(imm.reg.data.u32));
   } else {
      return false;
   }
   const int64_t offset = int64_t(i->getSrc(0)->reg.data.offset) + k;
   if (offset < -0x800000 || offset >= 0x800000 || !prog->getTarget()->insnCanLoadOffset(i, 0, int32_t(k)))
      return false;
   Value *np = bld.getSSA(8);
   if (qs == 0)
      bld.mkOp2(OP_ADD, TYPE_U64, np, rest, base);
   else
      bld.mkOp2(OP_ADD, TYPE_U64, np, base, rest);
   i->setIndirect(0, 0, np);
   i->setSrc(0, cloneShallow(func, i->getSrc(0)));
   i->src(0).get()->reg.data.offset = int32_t(offset);
   return true;
}

bool
GlobalOffsetFold::visit(BasicBlock *bb)
{
   for (Instruction *i = bb->getEntry(); i; i = i->next) {
      if ((i->op != OP_LOAD && i->op != OP_STORE) || !i->srcExists(0) ||
          i->src(0).getFile() != FILE_MEMORY_GLOBAL)
         continue;
      for (int n = 0; n < 4 && fold(i); ++n)
         ;
   }
   return true;
}

// =============================================================================

// pgr3-nx (2026-12-15, uam patch 16): what the recompiled vertex fetch leaves around its conversions, the same bits with
// fewer instructions: the half a conversion reads chosen by the conversion (CVT F16 / S16 / U16 .H1) and not masked or
// shifted out before it; a field's sign extended by the extract (SHL then SHR of an EXTBF or AND as one signed EXTBF); a
// mask of bits a shift left zero already; trunc then floor-to-integer as one conversion towards zero.
class ConversionFold : public Pass
{
public:
   bool masks = false;  // only maskSelect (after SelectArms, which looks for selects)

private:
   virtual bool visit(BasicBlock *);
   bool convert(Instruction *);
   bool signedField(Instruction *);
   bool shiftedMask(Instruction *);
   bool maskSelect(Instruction *);

   static Instruction *plain(Value *v)
   {
      Instruction *d = v && v->reg.file == FILE_GPR ? v->getUniqueInsn() : NULL;
      if (!d || d->getPredicate() || d->saturate || d->defCount() != 1 || d->flagsDef >= 0 || d->flagsSrc >= 0)
         return NULL;
      for (int c = 0; d->srcExists(c); ++c)
         if (d->src(c).mod || d->src(c).isIndirect(0))
            return NULL;
      return d;
   }
};

bool
ConversionFold::convert(Instruction *i)
{
   Instruction *d = plain(i->getSrc(0));
   ImmediateValue imm;
   if (!d)
      return false;
   if (typeSizeof(i->sType) == 2 && i->dType == TYPE_F32 && i->subOp == 0) {
      // Only bits 0-15 of the source are read.
      const int half = i->sType == TYPE_F16 ? 1 : 2;  // F2F's and I2F's selector of bits 16-31
      if (d->op == OP_AND) {
         const int s = d->src(1).getImmediate(imm) ? 1 : d->src(0).getImmediate(imm) ? 0 : -1;
         if (s < 0 || (imm.reg.data.u32 & 0xffff) != 0xffff || d->src(s ^ 1).getFile() != FILE_GPR)
            return false;
         i->setSrc(0, d->getSrc(s ^ 1));
         return true;
      }
      if (d->op == OP_SHR && d->src(1).getImmediate(imm) && imm.reg.data.u32 == 16 && typeSizeof(d->dType) == 4 &&
          d->src(0).getFile() == FILE_GPR) {
         i->setSrc(0, d->getSrc(0));
         i->subOp = half;
         return true;
      }
      if (d->op == OP_EXTBF && d->subOp == 0 && d->src(1).getImmediate(imm) && d->src(0).getFile() == FILE_GPR &&
          (imm.reg.data.u32 == 0x1010 || imm.reg.data.u32 == 0x1000)) {
         i->setSrc(0, d->getSrc(0));
         i->subOp = imm.reg.data.u32 == 0x1010 ? half : 0;
         return true;
      }
      return false;
   }
   if (i->dType == TYPE_S32 && i->sType == TYPE_F32 && i->subOp == 0 && d->op == OP_TRUNC && d->dType == TYPE_F32 &&
       d->sType == TYPE_F32 && d->src(0).getFile() == FILE_GPR && (i->ftz || !d->ftz)) {
      // (A denormal truncates to zero with or without ftz.)
      i->setSrc(0, d->getSrc(0));
      i->rnd = ROUND_Z;
      return true;
   }
   return false;
}

bool
ConversionFold::signedField(Instruction *i)
{
   ImmediateValue down, up, field;
   if (i->dType != TYPE_S32 || i->subOp || !i->src(1).getImmediate(down) || i->src(0).getFile() != FILE_GPR)
      return false;
   Instruction *shl = plain(i->getSrc(0));
   if (!shl || shl->op != OP_SHL || shl->subOp || !shl->src(1).getImmediate(up) || up.reg.data.u32 != down.reg.data.u32 ||
       !up.reg.data.u32 || up.reg.data.u32 >= 32 || shl->src(0).getFile() != FILE_GPR)
      return false;
   const uint32_t width = 32 - up.reg.data.u32;
   Value *x = shl->getSrc(0);
   uint32_t at = 0;
   if (Instruction *d = plain(x)) {
      // The bits of x the shifts keep (0 to width - 1), taken from where d took them.
      if (d->op == OP_EXTBF && d->subOp == 0 && d->src(1).getImmediate(field) && d->src(0).getFile() == FILE_GPR &&
          ((field.reg.data.u32 >> 8) & 0xff) >= width && (field.reg.data.u32 & 0xff) + width <= 32) {
         at = field.reg.data.u32 & 0xff;
         x = d->getSrc(0);
      } else if (d->op == OP_AND) {
         const int s = d->src(1).getImmediate(field) ? 1 : d->src(0).getImmediate(field) ? 0 : -1;
         const uint32_t keep = (1u << width) - 1;
         if (s >= 0 && (field.reg.data.u32 & keep) == keep && d->src(s ^ 1).getFile() == FILE_GPR)
            x = d->getSrc(s ^ 1);
      } else if (d->op == OP_SHR && d->dType == TYPE_U32 && d->src(1).getImmediate(field) &&
                 field.reg.data.u32 + width <= 32 && d->src(0).getFile() == FILE_GPR) {
         at = field.reg.data.u32;
         x = d->getSrc(0);
      }
   }
   i->op = OP_EXTBF;
   i->setSrc(0, x);
   i->setSrc(1, new_ImmediateValue(prog, (width << 8) | at));
   i->sType = TYPE_S32;
   return true;
}

bool
ConversionFold::shiftedMask(Instruction *i)
{
   ImmediateValue imm, sh;
   if (typeSizeof(i->dType) != 4 || isFloatType(i->dType) || i->src(0).mod || i->src(1).mod)
      return false;
   const int s = i->src(1).getImmediate(imm) ? 1 : i->src(0).getImmediate(imm) ? 0 : -1;
   if (s < 0 || i->src(s ^ 1).getFile() != FILE_GPR)
      return false;
   Instruction *d = plain(i->getSrc(s ^ 1));
   if (!d || d->op != OP_SHL || !d->src(1).getImmediate(sh) || sh.reg.data.u32 >= 32 ||
       (imm.reg.data.u32 >> sh.reg.data.u32) << sh.reg.data.u32 != ~0u << sh.reg.data.u32)
      return false;
   i->def(0).replace(i->getSrc(s ^ 1), false);
   return true;
}

// SLCT(x, 0, mask) and SLCT(0, x, mask), mask a compare's 0 or ~0 (through any NOT): AND(x, mask) or AND(x, ~mask), the same
// bits by the logic unit (one clock, not two) and without the NOT.
bool
ConversionFold::maskSelect(Instruction *i)
{
   if (typeSizeof(i->dType) != 4 || isFloatType(i->sType) || i->src(0).mod || i->src(1).mod || i->src(2).mod ||
       i->src(2).getFile() != FILE_GPR)
      return false;
   const CondCode cc = i->asCmp()->setCond;
   if (cc != CC_NE && cc != CC_EQ)
      return false;
   ImmediateValue zero;
   const int z = i->src(0).getImmediate(zero) && zero.reg.data.u32 == 0 ? 0 :
                 i->src(1).getImmediate(zero) && zero.reg.data.u32 == 0 ? 1 : -1;
   if (z < 0 || i->src(z ^ 1).getFile() != FILE_GPR)
      return false;
   bool inverted = (z == 0) != (cc == CC_EQ);  // x where the mask is 0
   Value *mask = i->getSrc(2);
   Instruction *d = plain(mask);
   while (d && d->op == OP_NOT && d->src(0).getFile() == FILE_GPR) {
      inverted = !inverted;
      mask = d->getSrc(0);
      d = plain(mask);
   }
   // (a compare's sources may have modifiers: only its result matters here)
   Instruction *set = mask->getUniqueInsn();
   if (!set || (set->op != OP_SET && set->op != OP_SET_AND && set->op != OP_SET_OR && set->op != OP_SET_XOR) ||
       set->getPredicate() || set->defCount() != 1 || (set->dType != TYPE_U32 && set->dType != TYPE_S32))
      return false;
   Value *x = i->getSrc(z ^ 1);
   i->op = OP_AND;
   i->dType = i->sType = TYPE_U32;
   i->setSrc(2, NULL);
   i->setSrc(0, x);
   i->setSrc(1, mask);
   i->src(1).mod = inverted ? Modifier(NV50_IR_MOD_NOT) : Modifier(0);
   return true;
}

bool
ConversionFold::visit(BasicBlock *bb)
{
   for (Instruction *i = bb->getEntry(), *next; i; i = next) {
      next = i->next;
      if (i->getPredicate() || i->defCount() != 1 || i->flagsDef >= 0 || i->flagsSrc >= 0 || i->fixed)
         continue;
      if (masks) {
         if (i->op == OP_SLCT)
            maskSelect(i);
      } else if (i->op == OP_CVT && !i->src(0).mod && i->src(0).getFile() == FILE_GPR) {
         for (int n = 0; n < 4 && convert(i); ++n)
            ;
      } else if (i->op == OP_SHR && !i->src(0).mod && !i->src(1).mod) {
         signedField(i);
      } else if (i->op == OP_AND) {
         shiftedMask(i);
      }
   }
   return true;
}

// =============================================================================

// banjo-nx (2026-10-18, banjo-nx's docs/deko3d-shader-optimisations.md): (x + k) << s as (x << s) + (k << s) (32-bit
// integers: the same bits, wrapping included). The recompiled vertex fetch reads the words of an element as
// _m0[i], _m0[i + 1u], ...: each address is (i + n) << 2 (+ the buffer); so they share i << 2 (LocalCSE) and add a
// constant each, one shift for all of them.
class ShlAddDistribute : public Pass
{
private:
   virtual bool visit(Instruction *);

   BuildUtil bld;
};

bool
ShlAddDistribute::visit(Instruction *i)
{
   if (i->op != OP_SHL || i->getPredicate() || i->saturate || typeSizeof(i->dType) != 4 || i->defCount() != 1 ||
       i->src(0).mod || i->src(1).mod || i->src(0).getFile() != FILE_GPR)
      return true;
   ImmediateValue s, k;
   if (!i->src(1).getImmediate(s) || s.reg.data.u32 >= 32)
      return true;
   Instruction *add = i->getSrc(0)->getInsn();
   if (!add || add->op != OP_ADD || add->getPredicate() || add->saturate || isFloatType(add->dType) ||
       typeSizeof(add->dType) != 4 || add->defCount() != 1 || add->flagsDef >= 0 || add->flagsSrc >= 0 ||
       add->src(0).mod || add->src(1).mod)
      return true;
   int ks;
   if (add->src(1).getImmediate(k) && add->src(0).getFile() == FILE_GPR)
      ks = 0;
   else if (add->src(0).getImmediate(k) && add->src(1).getFile() == FILE_GPR)
      ks = 1;
   else
      return true;
   bld.setPosition(i, false);
   Value *shifted = bld.mkOp2v(OP_SHL, i->dType, bld.getSSA(), add->getSrc(ks), bld.mkImm(s.reg.data.u32));
   i->op = OP_ADD;
   i->setSrc(0, shifted);
   i->setSrc(1, bld.mkImm(uint32_t(k.reg.data.u32 << s.reg.data.u32)));
   return true;
}

// =============================================================================

// banjo-nx (2026-10-18, banjo-nx's docs/deko3d-shader-optimisations.md): byte moves as PRMT.
// Xenos data is big-endian, and the recompiled shaders swap each word they read from memory with shifts and masks:
// the bytes of each 16-bit half, (x & 0x00ff00ff) << 8 | (x >> 8) & 0x00ff00ff (five instructions), and the
// halves, x << 16 | x >> 16 (three). Maxwell's PRMT puts any byte of a word (or zero) in each byte of the result in
// one instruction, and a PRMT of a PRMT is one PRMT. Any OR that only moves whole bytes of one value (byteMap: whole-byte
// shifts and masks, ORs, PRMTs; the four-term byte swap of the memory export shaders too) is one PRMT.
class PermuteOpt : public Pass
{
private:
   virtual bool visit(Instruction *);

   void byteMap(Value *, Value *&x, int bytes[4], int depth);
   bool visitOR(Instruction *);
   bool visitSLCT(Instruction *);
   // v as a PRMT of x (src0 and src2 both x) with selector 'sel' (an immediate or a register); x itself with
   // selector NULL and 'imm' 0x3210.
   bool permuteOf(Value *v, Value *&x, Value *&sel, uint32_t &immSel);
   static bool plain(const Instruction *);
   static bool imm(Instruction *, int s, uint32_t &);

   BuildUtil bld;
};

bool
PermuteOpt::plain(const Instruction *i)
{
   if (!i || i->getPredicate() || i->saturate || i->defCount() != 1)
      return false;
   if (typeSizeof(i->dType) != 4)
      return false;
   for (int s = 0; i->srcExists(s); ++s)
      if (i->src(s).mod)
         return false;
   return true;
}

bool
PermuteOpt::imm(Instruction *i, int s, uint32_t &v)
{
   ImmediateValue iv;
   if (!i->src(s).getImmediate(iv))
      return false;
   v = iv.reg.data.u32;
   return true;
}

static bool
byteMask(uint32_t m)
{
   for (int b = 0; b < 4; ++b) {
      const uint32_t byte = (m >> (8 * b)) & 0xff;
      if (byte != 0 && byte != 0xff)
         return false;
   }
   return true;
}

// The bytes of v as a byte move of one value x: for each byte of v, the byte of x (0-3) it is, or -1 for zero.
// Shifts by whole bytes, masks of whole bytes, ORs of two byte moves of the same value with no byte from both, and
// PRMTs with an immediate selector compose; any other value is x itself (bytes 0, 1, 2, 3).
void
PermuteOpt::byteMap(Value *v, Value *&x, int bytes[4], int depth)
{
   Instruction *i = v->getInsn();
   uint32_t k;
   int a[4], b[4];
   Value *xa = NULL, *xb = NULL;
   if (depth < 8 && plain(i)) {
      switch (i->op) {
      case OP_OR:
         if (i->src(0).getFile() == FILE_GPR && i->src(1).getFile() == FILE_GPR) {
            byteMap(i->getSrc(0), xa, a, depth + 1);
            byteMap(i->getSrc(1), xb, b, depth + 1);
            bool ok = xa == xb;
            for (int n = 0; ok && n < 4; ++n)
               ok = a[n] < 0 || b[n] < 0;
            if (ok) {
               x = xa;
               for (int n = 0; n < 4; ++n)
                  bytes[n] = a[n] >= 0 ? a[n] : b[n];
               return;
            }
         }
         break;
      case OP_AND: {
         const int is = imm(i, 1, k) ? 1 : (imm(i, 0, k) ? 0 : -1);
         if (is >= 0 && byteMask(k) && i->src(is ^ 1).getFile() == FILE_GPR) {
            byteMap(i->getSrc(is ^ 1), x, bytes, depth + 1);
            for (int n = 0; n < 4; ++n)
               if (!((k >> (8 * n)) & 0xff))
                  bytes[n] = -1;
            return;
         }
         break;
      }
      case OP_SHL:
      case OP_SHR:
         if ((i->op == OP_SHL || (!isSignedType(i->sType) && !isSignedType(i->dType))) && imm(i, 1, k) && k < 32 &&
             !(k & 7) && i->src(0).getFile() == FILE_GPR) {
            byteMap(i->getSrc(0), xa, a, depth + 1);
            const int shift = int(k / 8) * (i->op == OP_SHL ? 1 : -1);
            x = xa;
            for (int n = 0; n < 4; ++n) {
               const int from = n - shift;
               bytes[n] = (from >= 0 && from < 4) ? a[from] : -1;
            }
            return;
         }
         break;
      case OP_PERMT: {
         uint32_t sel, z;
         if (i->subOp == 0 && imm(i, 1, sel) && i->src(0).getFile() == FILE_GPR) {
            const bool same = i->getSrc(2) == i->getSrc(0);
            const bool zero = !same && imm(i, 2, z) && z == 0;
            byteMap(i->getSrc(0), xa, a, depth + 1);
            bool ok = true;
            for (int n = 0; ok && n < 4; ++n) {
               const uint32_t nib = (sel >> (4 * n)) & 0xf;
               if (nib & 8)
                  ok = false;  // the sign of a byte: not a byte move
               else if (nib < 4)
                  b[n] = a[nib];
               else if (same)
                  b[n] = a[nib - 4];
               else if (zero)
                  b[n] = -1;
               else
                  ok = false;
            }
            if (ok) {
               x = xa;
               for (int n = 0; n < 4; ++n)
                  bytes[n] = b[n];
               return;
            }
         }
         break;
      }
      default:
         break;
      }
   }
   x = v;
   for (int n = 0; n < 4; ++n)
      bytes[n] = n;
}

bool
PermuteOpt::visit(Instruction *i)
{
   if (i->op == OP_SLCT)
      return visitSLCT(i);
   return visitOR(i);
}

bool
PermuteOpt::permuteOf(Value *v, Value *&x, Value *&sel, uint32_t &immSel)
{
   Instruction *p = v->getInsn();
   if (p && p->op == OP_PERMT && plain(p) && p->subOp == 0 && p->getSrc(0) == p->getSrc(2)) {
      x = p->getSrc(0);
      sel = NULL;
      if (!imm(p, 1, immSel)) {
         if (p->src(1).getFile() != FILE_GPR)
            return false;
         sel = p->getSrc(1);
      }
      return true;
   }
   return false;
}

// A select between two byte permutes of one value (Renut's vertex fetch: the word as it is, its 16-bit halves'
// bytes swapped, its halves swapped, or both, by the fetch constant's endian mode, a value the same for the whole
// draw): one PRMT whose selector is the select of the two selectors (selects LocalCSE then makes one for all the
// words of a fetch).
bool
PermuteOpt::visitSLCT(Instruction *i)
{
   // integer selects only (a float one is an FCMP, whose operands are floats)
   if (!plain(i) || typeSizeof(i->dType) != 4 || isFloatType(i->dType) || !i->asCmp())
      return true;
   if (i->src(0).getFile() != FILE_GPR || i->src(1).getFile() != FILE_GPR)
      return true;
   Value *xa = NULL, *xb = NULL, *sa = NULL, *sb = NULL;
   uint32_t ia = 0x3210, ib = 0x3210;
   const bool pa = permuteOf(i->getSrc(0), xa, sa, ia);
   const bool pb = permuteOf(i->getSrc(1), xb, sb, ib);
   if (!pa && !pb)
      return true;
   if (!pa)
      xa = i->getSrc(0);
   if (!pb)
      xb = i->getSrc(1);
   if (xa != xb || xa->reg.file != FILE_GPR)
      return true;
   bld.setPosition(i, false);
   Value *va = sa ? sa : bld.loadImm(NULL, ia);
   Value *vb = sb ? sb : bld.loadImm(NULL, ib);
   Value *selector = bld.getSSA();
   bld.mkCmp(OP_SLCT, i->asCmp()->setCond, i->dType, selector, i->sType, va, vb, i->getSrc(2));
   i->op = OP_PERMT;
   i->subOp = 0;
   i->dType = i->sType = TYPE_U32;
   i->setSrc(0, xa);
   i->setSrc(1, selector);
   i->setSrc(2, xa);
   return true;
}

bool
PermuteOpt::visitOR(Instruction *i)
{
   if (i->op != OP_OR || !plain(i) || isFloatType(i->dType))
      return true;
   Value *x = NULL;
   int bytes[4];
   byteMap(i->getDef(0), x, bytes, 0);
   if (x == i->getDef(0) || x->reg.file != FILE_GPR)
      return true;  // not a byte move of one value
   uint32_t selector = 0;
   bool zero = false;
   for (int n = 0; n < 4; ++n) {
      int sel = bytes[n];
      if (sel < 0) {
         sel = 4;  // byte 0 of src2, zero
         zero = true;
      }
      selector |= uint32_t(sel) << (4 * n);
   }
   bld.setPosition(i, false);
   i->op = OP_PERMT;
   i->subOp = 0;
   i->dType = i->sType = TYPE_U32;
   i->setSrc(0, x);
   i->setSrc(1, bld.mkImm(selector));
   i->setSrc(2, zero ? bld.mkImm(0u) : x);
   return true;
}

// =============================================================================

// Split 64-bit MUL and MAD
class Split64BitOpPreRA : public Pass
{
private:
   virtual bool visit(BasicBlock *);
   void split64MulMad(Function *, Instruction *, DataType);

   BuildUtil bld;
};

bool
Split64BitOpPreRA::visit(BasicBlock *bb)
{
   Instruction *i, *next;
   Modifier mod;

   for (i = bb->getEntry(); i; i = next) {
      next = i->next;

      DataType hTy;
      switch (i->dType) {
      case TYPE_U64: hTy = TYPE_U32; break;
      case TYPE_S64: hTy = TYPE_S32; break;
      default:
         continue;
      }

      if (i->op == OP_MAD || i->op == OP_MUL)
         split64MulMad(func, i, hTy);
   }

   return true;
}

void
Split64BitOpPreRA::split64MulMad(Function *fn, Instruction *i, DataType hTy)
{
   assert(i->op == OP_MAD || i->op == OP_MUL);
   assert(!isFloatType(i->dType) && !isFloatType(i->sType));
   assert(typeSizeof(hTy) == 4);

   bld.setPosition(i, true);

   Value *zero = bld.mkImm(0u);
   Value *carry = bld.getSSA(1, FILE_FLAGS);

   // We want to compute `d = a * b (+ c)?`, where a, b, c and d are 64-bit
   // values (a, b and c might be 32-bit values), using 32-bit operations. This
   // gives the following operations:
   // * `d.low = low(a.low * b.low) (+ c.low)?`
   // * `d.high = low(a.high * b.low) + low(a.low * b.high)
   //           + high(a.low * b.low) (+ c.high)?`
   //
   // To compute the high bits, we can split in the following operations:
   // * `tmp1   = low(a.high * b.low) (+ c.high)?`
   // * `tmp2   = low(a.low * b.high) + tmp1`
   // * `d.high = high(a.low * b.low) + tmp2`
   //
   // mkSplit put lower bits at index 0 and higher bits at index 1

   Value *op1[2];
   if (i->getSrc(0)->reg.size == 8)
      bld.mkSplit(op1, 4, i->getSrc(0));
   else {
      op1[0] = i->getSrc(0);
      op1[1] = zero;
   }
   Value *op2[2];
   if (i->getSrc(1)->reg.size == 8)
      bld.mkSplit(op2, 4, i->getSrc(1));
   else {
      op2[0] = i->getSrc(1);
      op2[1] = zero;
   }

   Value *op3[2] = { NULL, NULL };
   if (i->op == OP_MAD) {
      if (i->getSrc(2)->reg.size == 8)
         bld.mkSplit(op3, 4, i->getSrc(2));
      else {
         op3[0] = i->getSrc(2);
         op3[1] = zero;
      }
   }

   Value *tmpRes1Hi = bld.getSSA();
   if (i->op == OP_MAD)
      bld.mkOp3(OP_MAD, hTy, tmpRes1Hi, op1[1], op2[0], op3[1]);
   else
      bld.mkOp2(OP_MUL, hTy, tmpRes1Hi, op1[1], op2[0]);

   Value *tmpRes2Hi = bld.mkOp3v(OP_MAD, hTy, bld.getSSA(), op1[0], op2[1], tmpRes1Hi);

   Value *def[2] = { bld.getSSA(), bld.getSSA() };

   // If it was a MAD, add the carry from the low bits
   // It is not needed if it was a MUL, since we added high(a.low * b.low) to
   // d.high
   if (i->op == OP_MAD)
      bld.mkOp3(OP_MAD, hTy, def[0], op1[0], op2[0], op3[0])->setFlagsDef(1, carry);
   else
      bld.mkOp2(OP_MUL, hTy, def[0], op1[0], op2[0]);

   Instruction *hiPart3 = bld.mkOp3(OP_MAD, hTy, def[1], op1[0], op2[0], tmpRes2Hi);
   hiPart3->subOp = NV50_IR_SUBOP_MUL_HIGH;
   if (i->op == OP_MAD)
      hiPart3->setFlagsSrc(3, carry);

   bld.mkOp2(OP_MERGE, i->dType, i->getDef(0), def[0], def[1]);

   delete_Instruction(fn->getProgram(), i);
}

// =============================================================================

static inline void
updateLdStOffset(Instruction *ldst, int32_t offset, Function *fn)
{
   if (offset != ldst->getSrc(0)->reg.data.offset) {
      if (ldst->getSrc(0)->refCount() > 1)
         ldst->setSrc(0, cloneShallow(fn, ldst->getSrc(0)));
      ldst->getSrc(0)->reg.data.offset = offset;
   }
}

// Combine loads and stores, forward stores to loads where possible.
class MemoryOpt : public Pass
{
private:
   class Record
   {
   public:
      Record *next;
      Instruction *insn;
      const Value *rel[2];
      const Value *base;
      int32_t offset;
      int8_t fileIndex;
      uint8_t size;
      bool locked;
      Record *prev;

      bool overlaps(const Instruction *ldst) const;

      inline void link(Record **);
      inline void unlink(Record **);
      inline void set(const Instruction *ldst);
   };

public:
   MemoryOpt();

   Record *loads[DATA_FILE_COUNT];
   Record *stores[DATA_FILE_COUNT];

   MemoryPool recordPool;

private:
   virtual bool visit(BasicBlock *);
   bool runOpt(BasicBlock *);

   Record **getList(const Instruction *);

   Record *findRecord(const Instruction *, bool load, bool& isAdjacent) const;

   // merge @insn into load/store instruction from @rec
   bool combineLd(Record *rec, Instruction *ld);
   bool combineSt(Record *rec, Instruction *st);

   bool replaceLdFromLd(Instruction *ld, Record *ldRec);
   bool replaceLdFromSt(Instruction *ld, Record *stRec);
   bool replaceStFromSt(Instruction *restrict st, Record *stRec);

   void addRecord(Instruction *ldst);
   void purgeRecords(Instruction *const st, DataFile);
   void lockStores(Instruction *const ld);
   void reset();

private:
   Record *prevRecord;
};

MemoryOpt::MemoryOpt() : recordPool(sizeof(MemoryOpt::Record), 6)
{
   for (int i = 0; i < DATA_FILE_COUNT; ++i) {
      loads[i] = NULL;
      stores[i] = NULL;
   }
   prevRecord = NULL;
}

void
MemoryOpt::reset()
{
   for (unsigned int i = 0; i < DATA_FILE_COUNT; ++i) {
      Record *it, *next;
      for (it = loads[i]; it; it = next) {
         next = it->next;
         recordPool.release(it);
      }
      loads[i] = NULL;
      for (it = stores[i]; it; it = next) {
         next = it->next;
         recordPool.release(it);
      }
      stores[i] = NULL;
   }
}

bool
MemoryOpt::combineLd(Record *rec, Instruction *ld)
{
   int32_t offRc = rec->offset;
   int32_t offLd = ld->getSrc(0)->reg.data.offset;
   int sizeRc = rec->size;
   int sizeLd = typeSizeof(ld->dType);
   int size = sizeRc + sizeLd;
   int d, j;

   // Port 2009, uam patch 41 (splatterhouse-nx, 2026-12-26): the GM107's LDC reads two words at once from an indirect address
   // (the bones' matrices); a direct word stays alone, an instruction reads it as its operand. The address must be a multiple
   // of 8, so its register is a shift left by 3 or more. Off: flags2 bit 262144.
   bool ldcPair = false;
   if (ld->getSrc(0)->reg.file == FILE_MEMORY_CONST && size == 8 && sizeLd == 4 && rec->rel[0] && !ld->subOp &&
       !rec->insn->subOp && prog->getTarget()->getChipset() >= NVISA_GM107_CHIPSET && !(g_banjo_flags2 & 262144u)) {
      const Instruction *a = rec->rel[0]->getInsn();
      while (a && a->op == OP_MOV && !a->getPredicate() && !a->saturate && !a->src(0).mod && typeSizeof(a->dType) == 4 &&
             a->getSrc(0)->reg.file == FILE_GPR)
         a = a->getSrc(0)->getInsn();
      ImmediateValue imm;
      ldcPair = a && a->op == OP_SHL && a->src(1).getImmediate(imm) && imm.reg.data.u32 >= 3 && imm.reg.data.u32 < 32;
   }
   if (!ldcPair && !prog->getTarget()->
       isAccessSupported(ld->getSrc(0)->reg.file, typeOfSize(size)))
      return false;
   // no unaligned loads
   if (((size == 0x8) && (MIN2(offLd, offRc) & 0x7)) ||
       ((size == 0xc) && (MIN2(offLd, offRc) & 0xf)))
      return false;
   // for compute indirect loads are not guaranteed to be aligned
   if (prog->getType() == Program::TYPE_COMPUTE && rec->rel[0])
      return false;
   // banjo-nx (2026-10-18): nor are global ones in any stage (GlobalOffsetFold: a storage buffer's words at
   // address + 4k, the address 4-byte aligned only)
   if ((banjoFlags & 2) && ld->getSrc(0)->reg.file == FILE_MEMORY_GLOBAL && rec->rel[0])
      return false;

   assert(sizeRc + sizeLd <= 16 && offRc != offLd);

   // lock any stores that overlap with the load being merged into the
   // existing record.
   lockStores(ld);

   for (j = 0; sizeRc; sizeRc -= rec->insn->getDef(j)->reg.size, ++j);

   if (offLd < offRc) {
      int sz;
      for (sz = 0, d = 0; sz < sizeLd; sz += ld->getDef(d)->reg.size, ++d);
      // d: nr of definitions in ld
      // j: nr of definitions in rec->insn, move:
      for (d = d + j - 1; j > 0; --j, --d)
         rec->insn->setDef(d, rec->insn->getDef(j - 1));

      if (rec->insn->getSrc(0)->refCount() > 1)
         rec->insn->setSrc(0, cloneShallow(func, rec->insn->getSrc(0)));
      rec->offset = rec->insn->getSrc(0)->reg.data.offset = offLd;

      d = 0;
   } else {
      d = j;
   }
   // move definitions of @ld to @rec->insn
   for (j = 0; sizeLd; ++j, ++d) {
      sizeLd -= ld->getDef(j)->reg.size;
      rec->insn->setDef(d, ld->getDef(j));
   }

   rec->size = size;
   rec->insn->getSrc(0)->reg.size = size;
   rec->insn->setType(typeOfSize(size));

   delete_Instruction(prog, ld);

   return true;
}

bool
MemoryOpt::combineSt(Record *rec, Instruction *st)
{
   int32_t offRc = rec->offset;
   int32_t offSt = st->getSrc(0)->reg.data.offset;
   int sizeRc = rec->size;
   int sizeSt = typeSizeof(st->dType);
   int s = sizeSt / 4;
   int size = sizeRc + sizeSt;
   int j, k;
   Value *src[4]; // no modifiers in ValueRef allowed for st
   Value *extra[3];

   if (!prog->getTarget()->
       isAccessSupported(st->getSrc(0)->reg.file, typeOfSize(size)))
      return false;
   // no unaligned stores
   if (size == 8 && MIN2(offRc, offSt) & 0x7)
      return false;
   // for compute indirect stores are not guaranteed to be aligned
   if (prog->getType() == Program::TYPE_COMPUTE && rec->rel[0])
      return false;
   // banjo-nx (2026-10-18): nor are global ones in any stage once GlobalOffsetFold runs (see combineLd)
   if ((banjoFlags & 2) && st->getSrc(0)->reg.file == FILE_MEMORY_GLOBAL && rec->rel[0])
      return false;

   // There's really no great place to put this in a generic manner. Seemingly
   // wide stores at 0x60 don't work in GS shaders on SM50+. Don't combine
   // those.
   if (prog->getTarget()->getChipset() >= NVISA_GM107_CHIPSET &&
       prog->getType() == Program::TYPE_GEOMETRY &&
       st->getSrc(0)->reg.file == FILE_SHADER_OUTPUT &&
       rec->rel[0] == NULL &&
       MIN2(offRc, offSt) == 0x60)
      return false;

   // remove any existing load/store records for the store being merged into
   // the existing record.
   purgeRecords(st, DATA_FILE_COUNT);

   st->takeExtraSources(0, extra); // save predicate and indirect address

   if (offRc < offSt) {
      // save values from @st
      for (s = 0; sizeSt; ++s) {
         sizeSt -= st->getSrc(s + 1)->reg.size;
         src[s] = st->getSrc(s + 1);
      }
      // set record's values as low sources of @st
      for (j = 1; sizeRc; ++j) {
         sizeRc -= rec->insn->getSrc(j)->reg.size;
         st->setSrc(j, rec->insn->getSrc(j));
      }
      // set saved values as high sources of @st
      for (k = j, j = 0; j < s; ++j)
         st->setSrc(k++, src[j]);

      updateLdStOffset(st, offRc, func);
   } else {
      for (j = 1; sizeSt; ++j)
         sizeSt -= st->getSrc(j)->reg.size;
      for (s = 1; sizeRc; ++j, ++s) {
         sizeRc -= rec->insn->getSrc(s)->reg.size;
         st->setSrc(j, rec->insn->getSrc(s));
      }
      rec->offset = offSt;
   }
   st->putExtraSources(0, extra); // restore pointer and predicate

   delete_Instruction(prog, rec->insn);
   rec->insn = st;
   rec->size = size;
   rec->insn->getSrc(0)->reg.size = size;
   rec->insn->setType(typeOfSize(size));
   return true;
}

void
MemoryOpt::Record::set(const Instruction *ldst)
{
   const Symbol *mem = ldst->getSrc(0)->asSym();
   fileIndex = mem->reg.fileIndex;
   rel[0] = ldst->getIndirect(0, 0);
   rel[1] = ldst->getIndirect(0, 1);
   offset = mem->reg.data.offset;
   base = mem->getBase();
   size = typeSizeof(ldst->sType);
}

void
MemoryOpt::Record::link(Record **list)
{
   next = *list;
   if (next)
      next->prev = this;
   prev = NULL;
   *list = this;
}

void
MemoryOpt::Record::unlink(Record **list)
{
   if (next)
      next->prev = prev;
   if (prev)
      prev->next = next;
   else
      *list = next;
}

MemoryOpt::Record **
MemoryOpt::getList(const Instruction *insn)
{
   if (insn->op == OP_LOAD || insn->op == OP_VFETCH)
      return &loads[insn->src(0).getFile()];
   return &stores[insn->src(0).getFile()];
}

void
MemoryOpt::addRecord(Instruction *i)
{
   Record **list = getList(i);
   Record *it = reinterpret_cast<Record *>(recordPool.allocate());

   it->link(list);
   it->set(i);
   it->insn = i;
   it->locked = false;
}

MemoryOpt::Record *
MemoryOpt::findRecord(const Instruction *insn, bool load, bool& isAdj) const
{
   const Symbol *sym = insn->getSrc(0)->asSym();
   const int size = typeSizeof(insn->sType);
   Record *rec = NULL;
   Record *it = load ? loads[sym->reg.file] : stores[sym->reg.file];

   for (; it; it = it->next) {
      if (it->locked && insn->op != OP_LOAD && insn->op != OP_VFETCH)
         continue;
      if ((it->offset >> 4) != (sym->reg.data.offset >> 4) ||
          it->rel[0] != insn->getIndirect(0, 0) ||
          it->fileIndex != sym->reg.fileIndex ||
          it->rel[1] != insn->getIndirect(0, 1))
         continue;

      if (it->offset < sym->reg.data.offset) {
         if (it->offset + it->size >= sym->reg.data.offset) {
            isAdj = (it->offset + it->size == sym->reg.data.offset);
            if (!isAdj)
               return it;
            if (!(it->offset & 0x7))
               rec = it;
         }
      } else {
         isAdj = it->offset != sym->reg.data.offset;
         if (size <= it->size && !isAdj)
            return it;
         else
         if (!(sym->reg.data.offset & 0x7))
            if (it->offset - size <= sym->reg.data.offset)
               rec = it;
      }
   }
   return rec;
}

bool
MemoryOpt::replaceLdFromSt(Instruction *ld, Record *rec)
{
   Instruction *st = rec->insn;
   int32_t offSt = rec->offset;
   int32_t offLd = ld->getSrc(0)->reg.data.offset;
   int d, s;

   for (s = 1; offSt != offLd && st->srcExists(s); ++s)
      offSt += st->getSrc(s)->reg.size;
   if (offSt != offLd)
      return false;

   for (d = 0; ld->defExists(d) && st->srcExists(s); ++d, ++s) {
      if (ld->getDef(d)->reg.size != st->getSrc(s)->reg.size)
         return false;
      if (st->getSrc(s)->reg.file != FILE_GPR)
         return false;
      ld->def(d).replace(st->src(s), false);
   }
   ld->bb->remove(ld);
   return true;
}

bool
MemoryOpt::replaceLdFromLd(Instruction *ldE, Record *rec)
{
   Instruction *ldR = rec->insn;
   int32_t offR = rec->offset;
   int32_t offE = ldE->getSrc(0)->reg.data.offset;
   int dR, dE;

   assert(offR <= offE);
   for (dR = 0; offR < offE && ldR->defExists(dR); ++dR)
      offR += ldR->getDef(dR)->reg.size;
   if (offR != offE)
      return false;

   for (dE = 0; ldE->defExists(dE) && ldR->defExists(dR); ++dE, ++dR) {
      if (ldE->getDef(dE)->reg.size != ldR->getDef(dR)->reg.size)
         return false;
      ldE->def(dE).replace(ldR->getDef(dR), false);
   }

   delete_Instruction(prog, ldE);
   return true;
}

bool
MemoryOpt::replaceStFromSt(Instruction *restrict st, Record *rec)
{
   const Instruction *const ri = rec->insn;
   Value *extra[3];

   int32_t offS = st->getSrc(0)->reg.data.offset;
   int32_t offR = rec->offset;
   int32_t endS = offS + typeSizeof(st->dType);
   int32_t endR = offR + typeSizeof(ri->dType);

   rec->size = MAX2(endS, endR) - MIN2(offS, offR);

   st->takeExtraSources(0, extra);

   if (offR < offS) {
      Value *vals[10];
      int s, n;
      int k = 0;
      // get non-replaced sources of ri
      for (s = 1; offR < offS; offR += ri->getSrc(s)->reg.size, ++s)
         vals[k++] = ri->getSrc(s);
      n = s;
      // get replaced sources of st
      for (s = 1; st->srcExists(s); offS += st->getSrc(s)->reg.size, ++s)
         vals[k++] = st->getSrc(s);
      // skip replaced sources of ri
      for (s = n; offR < endS; offR += ri->getSrc(s)->reg.size, ++s);
      // get non-replaced sources after values covered by st
      for (; offR < endR; offR += ri->getSrc(s)->reg.size, ++s)
         vals[k++] = ri->getSrc(s);
      assert((unsigned int)k <= ARRAY_SIZE(vals));
      for (s = 0; s < k; ++s)
         st->setSrc(s + 1, vals[s]);
      st->setSrc(0, ri->getSrc(0));
   } else
   if (endR > endS) {
      int j, s;
      for (j = 1; offR < endS; offR += ri->getSrc(j++)->reg.size);
      for (s = 1; offS < endS; offS += st->getSrc(s++)->reg.size);
      for (; offR < endR; offR += ri->getSrc(j++)->reg.size)
         st->setSrc(s++, ri->getSrc(j));
   }
   st->putExtraSources(0, extra);

   delete_Instruction(prog, rec->insn);

   rec->insn = st;
   rec->offset = st->getSrc(0)->reg.data.offset;

   st->setType(typeOfSize(rec->size));

   return true;
}

bool
MemoryOpt::Record::overlaps(const Instruction *ldst) const
{
   Record that;
   that.set(ldst);

   // This assumes that images/buffers can't overlap. They can.
   // TODO: Plumb the restrict logic through, and only skip when it's a
   // restrict situation, or there can implicitly be no writes.
   if (this->fileIndex != that.fileIndex && this->rel[1] == that.rel[1])
      return false;

   if (this->rel[0] || that.rel[0])
      return this->base == that.base;

   return
      (this->offset < that.offset + that.size) &&
      (this->offset + this->size > that.offset);
}

// We must not eliminate stores that affect the result of @ld if
// we find later stores to the same location, and we may no longer
// merge them with later stores.
// The stored value can, however, still be used to determine the value
// returned by future loads.
void
MemoryOpt::lockStores(Instruction *const ld)
{
   for (Record *r = stores[ld->src(0).getFile()]; r; r = r->next)
      if (!r->locked && r->overlaps(ld))
         r->locked = true;
}

// Prior loads from the location of @st are no longer valid.
// Stores to the location of @st may no longer be used to derive
// the value at it nor be coalesced into later stores.
void
MemoryOpt::purgeRecords(Instruction *const st, DataFile f)
{
   if (st)
      f = st->src(0).getFile();

   for (Record *r = loads[f]; r; r = r->next)
      if (!st || r->overlaps(st))
         r->unlink(&loads[f]);

   for (Record *r = stores[f]; r; r = r->next)
      if (!st || r->overlaps(st))
         r->unlink(&stores[f]);
}

bool
MemoryOpt::visit(BasicBlock *bb)
{
   bool ret = runOpt(bb);
   // Run again, one pass won't combine 4 32 bit ld/st to a single 128 bit ld/st
   // where 96 bit memory operations are forbidden.
   if (ret)
      ret = runOpt(bb);
   return ret;
}

bool
MemoryOpt::runOpt(BasicBlock *bb)
{
   Instruction *ldst, *next;
   Record *rec;
   bool isAdjacent = true;

   for (ldst = bb->getEntry(); ldst; ldst = next) {
      bool keep = true;
      bool isLoad = true;
      next = ldst->next;

      if (ldst->op == OP_LOAD || ldst->op == OP_VFETCH) {
         if (ldst->isDead()) {
            // might have been produced by earlier optimization
            delete_Instruction(prog, ldst);
            continue;
         }
      } else
      if (ldst->op == OP_STORE || ldst->op == OP_EXPORT) {
         if (typeSizeof(ldst->dType) == 4 &&
             ldst->src(1).getFile() == FILE_GPR &&
             ldst->getSrc(1)->getInsn()->op == OP_NOP) {
            delete_Instruction(prog, ldst);
            continue;
         }
         isLoad = false;
      } else {
         // TODO: maybe have all fixed ops act as barrier ?
         if (ldst->op == OP_CALL ||
             ldst->op == OP_BAR ||
             ldst->op == OP_MEMBAR) {
            purgeRecords(NULL, FILE_MEMORY_LOCAL);
            purgeRecords(NULL, FILE_MEMORY_GLOBAL);
            purgeRecords(NULL, FILE_MEMORY_SHARED);
            purgeRecords(NULL, FILE_SHADER_OUTPUT);
         } else
         if (ldst->op == OP_ATOM || ldst->op == OP_CCTL) {
            if (ldst->src(0).getFile() == FILE_MEMORY_GLOBAL) {
               purgeRecords(NULL, FILE_MEMORY_LOCAL);
               purgeRecords(NULL, FILE_MEMORY_GLOBAL);
               purgeRecords(NULL, FILE_MEMORY_SHARED);
            } else {
               purgeRecords(NULL, ldst->src(0).getFile());
            }
         } else
         if (ldst->op == OP_EMIT || ldst->op == OP_RESTART) {
            purgeRecords(NULL, FILE_SHADER_OUTPUT);
         }
         continue;
      }
      if (ldst->getPredicate()) // TODO: handle predicated ld/st
         continue;
      if (ldst->perPatch) // TODO: create separate per-patch lists
         continue;

      if (isLoad) {
         DataFile file = ldst->src(0).getFile();

         // if ld l[]/g[] look for previous store to eliminate the reload
         if (file == FILE_MEMORY_GLOBAL || file == FILE_MEMORY_LOCAL) {
            // TODO: shared memory ?
            rec = findRecord(ldst, false, isAdjacent);
            if (rec && !isAdjacent)
               keep = !replaceLdFromSt(ldst, rec);
         }

         // or look for ld from the same location and replace this one
         rec = keep ? findRecord(ldst, true, isAdjacent) : NULL;
         if (rec) {
            if (!isAdjacent)
               keep = !replaceLdFromLd(ldst, rec);
            else
               // or combine a previous load with this one
               keep = !combineLd(rec, ldst);
         }
         if (keep)
            lockStores(ldst);
      } else {
         rec = findRecord(ldst, false, isAdjacent);
         if (rec) {
            if (!isAdjacent)
               keep = !replaceStFromSt(ldst, rec);
            else
               keep = !combineSt(rec, ldst);
         }
         if (keep)
            purgeRecords(ldst, DATA_FILE_COUNT);
      }
      if (keep)
         addRecord(ldst);
   }
   reset();

   return true;
}

// =============================================================================

// Turn control flow into predicated instructions (after register allocation !).
// TODO:
// Could move this to before register allocation on NVC0 and also handle nested
// constructs.
class FlatteningPass : public Pass
{
private:
   virtual bool visit(Function *);
   virtual bool visit(BasicBlock *);

   bool tryPredicateConditional(BasicBlock *);
   void predicateInstructions(BasicBlock *, Value *pred, CondCode cc);
   void tryPropagateBranch(BasicBlock *);
   inline bool isConstantCondition(Value *pred);
   inline bool mayPredicate(const Instruction *, const Value *pred) const;
   inline void removeFlow(Instruction *);

   uint8_t gpr_unit;
};

bool
FlatteningPass::isConstantCondition(Value *pred)
{
   Instruction *insn = pred->getUniqueInsn();
   assert(insn);
   if (insn->op != OP_SET || insn->srcExists(2))
      return false;

   for (int s = 0; s < 2 && insn->srcExists(s); ++s) {
      Instruction *ld = insn->getSrc(s)->getUniqueInsn();
      DataFile file;
      if (ld) {
         if (ld->op != OP_MOV && ld->op != OP_LOAD)
            return false;
         if (ld->src(0).isIndirect(0))
            return false;
         file = ld->src(0).getFile();
      } else {
         file = insn->src(s).getFile();
         // catch $r63 on NVC0 and $r63/$r127 on NV50. Unfortunately maxGPR is
         // in register "units", which can vary between targets.
         if (file == FILE_GPR) {
            Value *v = insn->getSrc(s);
            int bytes = v->reg.data.id * MIN2(v->reg.size, 4);
            int units = bytes >> gpr_unit;
            if (units > prog->maxGPR)
               file = FILE_IMMEDIATE;
         }
      }
      if (file != FILE_IMMEDIATE && file != FILE_MEMORY_CONST)
         return false;
   }
   return true;
}

void
FlatteningPass::removeFlow(Instruction *insn)
{
   FlowInstruction *term = insn ? insn->asFlow() : NULL;
   if (!term)
      return;
   Graph::Edge::Type ty = term->bb->cfg.outgoing().getType();

   if (term->op == OP_BRA) {
      // TODO: this might get more difficult when we get arbitrary BRAs
      if (ty == Graph::Edge::CROSS || ty == Graph::Edge::BACK)
         return;
   } else
   if (term->op != OP_JOIN)
      return;

   Value *pred = term->getPredicate();

   delete_Instruction(prog, term);

   if (pred && pred->refCount() == 0) {
      Instruction *pSet = pred->getUniqueInsn();
      pred->join->reg.data.id = -1; // deallocate
      if (pSet->isDead())
         delete_Instruction(prog, pSet);
   }
}

void
FlatteningPass::predicateInstructions(BasicBlock *bb, Value *pred, CondCode cc)
{
   for (Instruction *i = bb->getEntry(); i; i = i->next) {
      if (i->isNop())
         continue;
      assert(!i->getPredicate());
      i->setPredicate(cc, pred);
   }
   removeFlow(bb->getExit());
}

bool
FlatteningPass::mayPredicate(const Instruction *insn, const Value *pred) const
{
   if (insn->isPseudo())
      return true;
   // TODO: calls where we don't know which registers are modified

   if (!prog->getTarget()->mayPredicate(insn, pred))
      return false;
   for (int d = 0; insn->defExists(d); ++d)
      if (insn->getDef(d)->equals(pred))
         return false;
   return true;
}

// If we jump to BRA/RET/EXIT, replace the jump with it.
// NOTE: We do not update the CFG anymore here !
//
// TODO: Handle cases where we skip over a branch (maybe do that elsewhere ?):
//  BB:0
//   @p0 bra BB:2 -> @!p0 bra BB:3 iff (!) BB:2 immediately adjoins BB:1
//  BB1:
//   bra BB:3
//  BB2:
//   ...
//  BB3:
//   ...
void
FlatteningPass::tryPropagateBranch(BasicBlock *bb)
{
   for (Instruction *i = bb->getExit(); i && i->op == OP_BRA; i = i->prev) {
      BasicBlock *bf = i->asFlow()->target.bb;

      if (bf->getInsnCount() != 1)
         continue;

      FlowInstruction *bra = i->asFlow();
      FlowInstruction *rep = bf->getExit()->asFlow();

      if (!rep || rep->getPredicate())
         continue;
      if (rep->op != OP_BRA &&
          rep->op != OP_JOIN &&
          rep->op != OP_EXIT)
         continue;

      // TODO: If there are multiple branches to @rep, only the first would
      // be replaced, so only remove them after this pass is done ?
      // Also, need to check all incident blocks for fall-through exits and
      // add the branch there.
      bra->op = rep->op;
      bra->target.bb = rep->target.bb;
      if (bf->cfg.incidentCount() == 1)
         bf->remove(rep);
   }
}

bool
FlatteningPass::visit(Function *fn)
{
   gpr_unit = prog->getTarget()->getFileUnit(FILE_GPR);

   return true;
}

bool
FlatteningPass::visit(BasicBlock *bb)
{
   if (tryPredicateConditional(bb))
      return true;

   // try to attach join to previous instruction
   if (prog->getTarget()->hasJoin) {
      Instruction *insn = bb->getExit();
      if (insn && insn->op == OP_JOIN && !insn->getPredicate()) {
         insn = insn->prev;
         if (insn && !insn->getPredicate() &&
             !insn->asFlow() &&
             insn->op != OP_DISCARD &&
             insn->op != OP_TEXBAR &&
             !isTextureOp(insn->op) && // probably just nve4
             !isSurfaceOp(insn->op) && // not confirmed
             insn->op != OP_LINTERP && // probably just nve4
             insn->op != OP_PINTERP && // probably just nve4
             ((insn->op != OP_LOAD && insn->op != OP_STORE && insn->op != OP_ATOM) ||
              (typeSizeof(insn->dType) <= 4 && !insn->src(0).isIndirect(0))) &&
             !insn->isNop()) {
            insn->join = 1;
            bb->remove(bb->getExit());
            return true;
         }
      }
   }

   tryPropagateBranch(bb);

   return true;
}

bool
FlatteningPass::tryPredicateConditional(BasicBlock *bb)
{
   BasicBlock *bL = NULL, *bR = NULL;
   unsigned int nL = 0, nR = 0, limit = 12;
   Instruction *insn;
   unsigned int mask;

   mask = bb->initiatesSimpleConditional();
   if (!mask)
      return false;

   assert(bb->getExit());
   Value *pred = bb->getExit()->getPredicate();
   assert(pred);

   if (isConstantCondition(pred))
      limit = 4;

   Graph::EdgeIterator ei = bb->cfg.outgoing();

   if (mask & 1) {
      bL = BasicBlock::get(ei.getNode());
      for (insn = bL->getEntry(); insn; insn = insn->next, ++nL)
         if (!mayPredicate(insn, pred))
            return false;
      if (nL > limit)
         return false; // too long, do a real branch
   }
   ei.next();

   if (mask & 2) {
      bR = BasicBlock::get(ei.getNode());
      for (insn = bR->getEntry(); insn; insn = insn->next, ++nR)
         if (!mayPredicate(insn, pred))
            return false;
      if (nR > limit)
         return false; // too long, do a real branch
   }

   if (bL)
      predicateInstructions(bL, pred, bb->getExit()->cc);
   if (bR)
      predicateInstructions(bR, pred, inverseCondCode(bb->getExit()->cc));

   if (bb->joinAt) {
      bb->remove(bb->joinAt);
      bb->joinAt = NULL;
   }
   removeFlow(bb->getExit()); // delete the branch/join at the fork point

   // remove potential join operations at the end of the conditional
   if (prog->getTarget()->joinAnterior) {
      bb = BasicBlock::get((bL ? bL : bR)->cfg.outgoing().getNode());
      if (bb->getEntry() && bb->getEntry()->op == OP_JOIN)
         removeFlow(bb->getEntry());
   }

   return true;
}

// =============================================================================

// Fold Immediate into MAD; must be done after register allocation due to
// constraint SDST == SSRC2
// TODO:
// Does NVC0+ have other situations where this pass makes sense?
class PostRaLoadPropagation : public Pass
{
private:
   virtual bool visit(Instruction *);

   void handleMADforNV50(Instruction *);
   void handleMADforNVC0(Instruction *);
};

static bool
post_ra_dead(Instruction *i)
{
   for (int d = 0; i->defExists(d); ++d)
      if (i->getDef(d)->refCount())
         return false;
   return true;
}

// Fold Immediate into MAD; must be done after register allocation due to
// constraint SDST == SSRC2
void
PostRaLoadPropagation::handleMADforNV50(Instruction *i)
{
   if (i->def(0).getFile() != FILE_GPR ||
       i->src(0).getFile() != FILE_GPR ||
       i->src(1).getFile() != FILE_GPR ||
       i->src(2).getFile() != FILE_GPR ||
       i->getDef(0)->reg.data.id != i->getSrc(2)->reg.data.id)
      return;

   if (i->getDef(0)->reg.data.id >= 64 ||
       i->getSrc(0)->reg.data.id >= 64)
      return;

   if (i->flagsSrc >= 0 && i->getSrc(i->flagsSrc)->reg.data.id != 0)
      return;

   if (i->getPredicate())
      return;

   Value *vtmp;
   Instruction *def = i->getSrc(1)->getInsn();

   if (def && def->op == OP_SPLIT && typeSizeof(def->sType) == 4)
      def = def->getSrc(0)->getInsn();
   if (def && def->op == OP_MOV && def->src(0).getFile() == FILE_IMMEDIATE) {
      vtmp = i->getSrc(1);
      if (isFloatType(i->sType)) {
         i->setSrc(1, def->getSrc(0));
      } else {
         ImmediateValue val;
         // getImmediate has side-effects on the argument so this *shouldn't*
         // be folded into the assert
         MAYBE_UNUSED bool ret = def->src(0).getImmediate(val);
         assert(ret);
         if (i->getSrc(1)->reg.data.id & 1)
            val.reg.data.u32 >>= 16;
         val.reg.data.u32 &= 0xffff;
         i->setSrc(1, new_ImmediateValue(prog, val.reg.data.u32));
      }

      /* There's no post-RA dead code elimination, so do it here
       * XXX: if we add more code-removing post-RA passes, we might
       *      want to create a post-RA dead-code elim pass */
      if (post_ra_dead(vtmp->getInsn())) {
         Value *src = vtmp->getInsn()->getSrc(0);
         // Careful -- splits will have already been removed from the
         // functions. Don't double-delete.
         if (vtmp->getInsn()->bb)
            delete_Instruction(prog, vtmp->getInsn());
         if (src->getInsn() && post_ra_dead(src->getInsn()))
            delete_Instruction(prog, src->getInsn());
      }
   }
}

void
PostRaLoadPropagation::handleMADforNVC0(Instruction *i)
{
   if (i->def(0).getFile() != FILE_GPR ||
       i->src(0).getFile() != FILE_GPR ||
       i->src(1).getFile() != FILE_GPR ||
       i->src(2).getFile() != FILE_GPR ||
       i->getDef(0)->reg.data.id != i->getSrc(2)->reg.data.id)
      return;

   // TODO: gm107 can also do this for S32, maybe other chipsets as well
   if (i->dType != TYPE_F32)
      return;

   if ((i->src(2).mod | Modifier(NV50_IR_MOD_NEG)) != Modifier(NV50_IR_MOD_NEG))
      return;

   ImmediateValue val;
   int s;

   if (i->src(0).getImmediate(val))
      s = 1;
   else if (i->src(1).getImmediate(val))
      s = 0;
   else
      return;

   if ((i->src(s).mod | Modifier(NV50_IR_MOD_NEG)) != Modifier(NV50_IR_MOD_NEG))
      return;

   if (s == 1)
      i->swapSources(0, 1);

   Instruction *imm = i->getSrc(1)->getInsn();
   i->setSrc(1, imm->getSrc(0));
   if (post_ra_dead(imm))
      delete_Instruction(prog, imm);
}

bool
PostRaLoadPropagation::visit(Instruction *i)
{
   switch (i->op) {
   case OP_FMA:
   case OP_MAD:
      if (prog->getTarget()->getChipset() < 0xc0)
         handleMADforNV50(i);
      else
         handleMADforNVC0(i);
      break;
   default:
      break;
   }

   return true;
}

// =============================================================================

// Common subexpression elimination. Stupid O^2 implementation.
class LocalCSE : public Pass
{
private:
   virtual bool visit(BasicBlock *);

   inline bool tryReplace(Instruction **, Instruction *);

   DLList ops[OP_LAST + 1];
};

class GlobalCSE : public Pass
{
private:
   virtual bool visit(BasicBlock *);
};

bool
Instruction::isActionEqual(const Instruction *that) const
{
   if (this->op != that->op ||
       this->dType != that->dType ||
       this->sType != that->sType)
      return false;
   if (this->cc != that->cc)
      return false;

   if (this->asTex()) {
      if (memcmp(&this->asTex()->tex,
                 &that->asTex()->tex,
                 sizeof(this->asTex()->tex)))
         return false;
   } else
   if (this->asCmp()) {
      if (this->asCmp()->setCond != that->asCmp()->setCond)
         return false;
   } else
   if (this->asFlow()) {
      return false;
   } else
   if (this->op == OP_PHI && this->bb != that->bb) {
      /* TODO: we could probably be a bit smarter here by following the
       * control flow, but honestly, it is quite painful to check */
      return false;
   } else {
      if (this->ipa != that->ipa ||
          this->lanes != that->lanes ||
          this->perPatch != that->perPatch)
         return false;
      if (this->postFactor != that->postFactor)
         return false;
   }

   if (this->subOp != that->subOp ||
       this->saturate != that->saturate ||
       this->rnd != that->rnd ||
       this->ftz != that->ftz ||
       this->dnz != that->dnz ||
       this->cache != that->cache ||
       this->mask != that->mask)
      return false;

   return true;
}

bool
Instruction::isResultEqual(const Instruction *that) const
{
   unsigned int d, s;

   // NOTE: location of discard only affects tex with liveOnly and quadops
   if (!this->defExists(0) && this->op != OP_DISCARD)
      return false;

   if (!isActionEqual(that))
      return false;

   if (this->predSrc != that->predSrc)
      return false;

   for (d = 0; this->defExists(d); ++d) {
      if (!that->defExists(d) ||
          !this->getDef(d)->equals(that->getDef(d), false))
         return false;
   }
   if (that->defExists(d))
      return false;

   for (s = 0; this->srcExists(s); ++s) {
      if (!that->srcExists(s))
         return false;
      if (this->src(s).mod != that->src(s).mod)
         return false;
      if (!this->getSrc(s)->equals(that->getSrc(s), true))
         return false;
   }
   if (that->srcExists(s))
      return false;

   if (op == OP_LOAD || op == OP_VFETCH || op == OP_ATOM) {
      switch (src(0).getFile()) {
      case FILE_MEMORY_CONST:
      case FILE_SHADER_INPUT:
         return true;
      case FILE_SHADER_OUTPUT:
         return bb->getProgram()->getType() == Program::TYPE_TESSELLATION_EVAL;
      default:
         return false;
      }
   }

   return true;
}

// pull through common expressions from different in-blocks
bool
GlobalCSE::visit(BasicBlock *bb)
{
   Instruction *phi, *next, *ik;
   int s;

   // TODO: maybe do this with OP_UNION, too

   for (phi = bb->getPhi(); phi && phi->op == OP_PHI; phi = next) {
      next = phi->next;
      if (phi->getSrc(0)->refCount() > 1)
         continue;
      ik = phi->getSrc(0)->getInsn();
      if (!ik)
         continue; // probably a function input
      if (ik->defCount(0xff) > 1)
         continue; // too painful to check if we can really push this forward
      for (s = 1; phi->srcExists(s); ++s) {
         if (phi->getSrc(s)->refCount() > 1)
            break;
         if (!phi->getSrc(s)->getInsn() ||
             !phi->getSrc(s)->getInsn()->isResultEqual(ik))
            break;
      }
      if (!phi->srcExists(s)) {
         assert(ik->op != OP_PHI);
         Instruction *entry = bb->getEntry();
         ik->bb->remove(ik);
         if (!entry || entry->op != OP_JOIN)
            bb->insertHead(ik);
         else
            bb->insertAfter(entry, ik);
         ik->setDef(0, phi->getDef(0));
         delete_Instruction(prog, phi);
      }
   }

   return true;
}

bool
LocalCSE::tryReplace(Instruction **ptr, Instruction *i)
{
   Instruction *old = *ptr;

   // TODO: maybe relax this later (causes trouble with OP_UNION)
   if (i->isPredicated())
      return false;

   if (!old->isResultEqual(i))
      return false;

   for (int d = 0; old->defExists(d); ++d)
      old->def(d).replace(i->getDef(d), false);
   delete_Instruction(prog, old);
   *ptr = NULL;
   return true;
}

bool
LocalCSE::visit(BasicBlock *bb)
{
   unsigned int replaced;

   do {
      Instruction *ir, *next;

      replaced = 0;

      // will need to know the order of instructions
      int serial = 0;
      for (ir = bb->getFirst(); ir; ir = ir->next)
         ir->serial = serial++;

      for (ir = bb->getFirst(); ir; ir = next) {
         int s;
         Value *src = NULL;

         next = ir->next;

         if (ir->fixed) {
            ops[ir->op].insert(ir);
            continue;
         }

         for (s = 0; ir->srcExists(s); ++s)
            if (ir->getSrc(s)->asLValue())
               if (!src || ir->getSrc(s)->refCount() < src->refCount())
                  src = ir->getSrc(s);

         if (src) {
            for (Value::UseIterator it = src->uses.begin();
                 it != src->uses.end(); ++it) {
               Instruction *ik = (*it)->getInsn();
               if (ik && ik->bb == ir->bb && ik->serial < ir->serial)
                  if (tryReplace(&ir, ik))
                     break;
            }
         } else {
            DLLIST_FOR_EACH(&ops[ir->op], iter)
            {
               Instruction *ik = reinterpret_cast<Instruction *>(iter.get());
               if (tryReplace(&ir, ik))
                  break;
            }
         }

         if (ir)
            ops[ir->op].insert(ir);
         else
            ++replaced;
      }
      for (unsigned int i = 0; i <= OP_LAST; ++i)
         ops[i].clear();

   } while (replaced);

   return true;
}

// =============================================================================

// banjo-nx (2026-10-18): global value numbering over the dominator tree (banjo flag 32). LocalCSE only replaces
// within a block, and GlobalCSE only pulls identical phi sources into the join; here an instruction that computes
// what an instruction of a dominating block (or an earlier one of its own) computes reuses that result: the texture
// fetches of Renut's early alpha test repeated in the main body, constant buffer loads, conversions, special
// functions, arithmetic. Equivalent: the same value, or the same pure operation of equivalent sources (found by a
// structural hash, then checked); a texture fetch whatever the write masks (the dominating one's mask is widened:
// the early alpha test reads only the alpha). Blocks in dominator tree preorder (a dominator's survivors are final
// when a block it dominates is visited); pure instructions only (loads only of constant buffers and inputs),
// unpredicated, not fixed. Interpolations are equivalent but not replaced with flag 128 (an interpolation again is
// one instruction; a register held through the alpha test raised the GPRs of 3A25 from 39 to 43).
//
// Phis too, in a function without loops: an if / else whose join is dominated by an earlier one's, branching on an
// equivalent condition, with equivalent values on each side, gives the earlier join's value (the fur shader's
// alpha, read by its early alpha test through the same uniform branches as by its main body). The side an incoming
// edge comes from is the successor of the branch that dominates it, entered only from the branch.
class DomCSE : public Pass
{
public:
   DomCSE() : keepInterp(banjoFlags & 128), costlyOnly(banjoFlags & 64) { }
   unsigned replaced = 0;

private:
   virtual bool visit(Function *);
   virtual bool visit(BasicBlock *) { return false; }
   bool pure(const Instruction *) const;
   bool replaceable(const Instruction *) const;
   void visitBlock(BasicBlock *);
   bool equivalent(Value *, Value *, int depth);
   bool phisEquivalent(Instruction *, Instruction *, int depth);
   bool instructionsEquivalent(Instruction *, Instruction *, Value *, Value *, int depth);
   bool sameComputation(Instruction *, Instruction *);
   bool sourcesEquivalent(Instruction *, Instruction *, int depth);
   int side(BasicBlock *h, BasicBlock *j, BasicBlock *pred) const;
   Value *texDef(TexInstruction *, int c);
   uint64_t valueHash(Value *);
   uint64_t instructionHash(Instruction *);

   const bool keepInterp;
   const bool costlyOnly;  // flag 64: only the costly ones (texture, interpolation, load, MUFU, conversion, division)
   bool loops = false;
   std::map<std::pair<Value *, Value *>, bool> memo;
   std::unordered_map<Value *, uint64_t> hashes;
   std::unordered_multimap<uint64_t, Instruction *> table;
};

bool
DomCSE::pure(const Instruction *i) const
{
   if (i->fixed || i->isPredicated() || !i->defExists(0) || i->asFlow())
      return false;
   switch (i->op) {
   case OP_MOV: case OP_SPLIT: case OP_MERGE:
   case OP_LOAD: case OP_VFETCH:
   case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_MAD: case OP_FMA: case OP_SAD:
   case OP_SHLADD: case OP_XMAD: case OP_ABS: case OP_NEG: case OP_NOT: case OP_AND: case OP_OR: case OP_XOR:
   case OP_SHL: case OP_SHR: case OP_MAX: case OP_MIN: case OP_SAT: case OP_CEIL: case OP_FLOOR: case OP_TRUNC:
   case OP_CVT: case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SET: case OP_SELP: case OP_SLCT:
   case OP_RCP: case OP_RSQ: case OP_LG2: case OP_SIN: case OP_COS: case OP_EX2: case OP_EXP: case OP_LOG:
   case OP_PRESIN: case OP_PREEX2: case OP_SQRT: case OP_POW:
   case OP_LINTERP: case OP_PINTERP:
   case OP_TEX: case OP_TXB: case OP_TXL: case OP_TXF: case OP_TXQ: case OP_TXD: case OP_TXG: case OP_TXLQ:
   case OP_POPCNT: case OP_INSBF: case OP_EXTBF: case OP_BFIND: case OP_PERMT:
      break;
   default:
      return false;
   }
   if (i->op == OP_LOAD || i->op == OP_VFETCH) {
      const DataFile f = i->src(0).getFile();
      if (f != FILE_MEMORY_CONST && f != FILE_SHADER_INPUT)
         return false;
   }
   return true;
}

bool
DomCSE::replaceable(const Instruction *i) const
{
   if (i->op == OP_MOV)
      return false;  // a copy (of an immediate) is reused where it is: no longer live range
   if (keepInterp && (i->op == OP_LINTERP || i->op == OP_PINTERP))
      return false;
   if (costlyOnly) {
      switch (i->op) {
      case OP_TEX: case OP_TXB: case OP_TXL: case OP_TXF: case OP_TXQ: case OP_TXD: case OP_TXG: case OP_TXLQ:
      case OP_LINTERP: case OP_PINTERP: case OP_LOAD: case OP_VFETCH:
      case OP_RCP: case OP_RSQ: case OP_LG2: case OP_SIN: case OP_COS: case OP_EX2: case OP_PRESIN: case OP_PREEX2:
      case OP_SQRT: case OP_POW: case OP_EXP: case OP_LOG: case OP_DIV: case OP_MOD: case OP_CVT:
         return true;
      default:
         return false;
      }
   }
   return true;
}

static uint64_t
hashMix(uint64_t h, uint64_t v)
{
   h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
   return h * 0xff51afd7ed558ccdull;
}

// The component a texture instruction's def holds (its defs are the set bits of its write mask, in order).
static int
texComponent(const TexInstruction *t, const Value *v)
{
   int d = 0;
   for (int c = 0; c < 4; ++c) {
      if (!(t->tex.mask & (1 << c)))
         continue;
      if (t->getDef(d) == v)
         return c;
      ++d;
   }
   return -1;
}

uint64_t
DomCSE::instructionHash(Instruction *i)
{
   uint64_t h = hashMix(i->op, uint64_t(i->dType) << 8 | uint64_t(i->sType) << 16 | uint64_t(i->subOp) << 24);
   h = hashMix(h, uint64_t(i->cc) | uint64_t(i->saturate) << 8 | uint64_t(i->rnd) << 9 | uint64_t(i->ftz) << 13 |
                  uint64_t(i->dnz) << 14 | uint64_t(i->ipa) << 16 | uint64_t(i->mask) << 24);
   if (const TexInstruction *t = i->asTex()) {
      auto tex = t->tex;
      tex.mask = 0;
      const unsigned char *b = reinterpret_cast<const unsigned char *>(&tex);
      for (size_t k = 0; k < sizeof(tex); ++k)
         h = hashMix(h, b[k]);
   }
   for (int s = 0; i->srcExists(s); ++s) {
      uint64_t m = 0;
      for (int k = 0; k < 8; ++k)
         if (i->src(s).mod & Modifier(1u << k))
            m |= 1u << k;
      h = hashMix(hashMix(h, valueHash(i->getSrc(s))),
                  m | uint64_t(uint8_t(i->src(s).indirect[0])) << 8 | uint64_t(uint8_t(i->src(s).indirect[1])) << 16);
   }
   return h;
}

uint64_t
DomCSE::valueHash(Value *v)
{
   if (!v)
      return 0;
   auto it = hashes.find(v);
   if (it != hashes.end())
      return it->second;
   uint64_t h;
   if (v->asImm()) {
      h = hashMix(hashMix(1, v->reg.file), v->reg.data.u64 ^ (uint64_t(v->reg.size) << 56));
   } else if (v->asSym()) {
      h = hashMix(hashMix(2, v->reg.file), uint64_t(v->reg.fileIndex) << 32 | uint32_t(v->reg.data.offset));
   } else {
      Instruction *i = v->asLValue() ? v->getInsn() : NULL;
      if (i && i->op != OP_PHI && pure(i)) {
         int d = -1;
         if (i->asTex())
            d = texComponent(i->asTex(), v);
         else
            for (int k = 0; i->defExists(k); ++k)
               if (i->getDef(k) == v)
                  d = k;
         h = hashMix(instructionHash(i), uint64_t(d + 1) | uint64_t(v->reg.file) << 8);
      } else {
         h = hashMix(3, uint64_t(uintptr_t(v)));
      }
   }
   hashes[v] = h;
   return h;
}

// Which edge of h's conditional branch reaches j through pred: 0 the taken one, 1 the other; -1 unknown.
int
DomCSE::side(BasicBlock *h, BasicBlock *j, BasicBlock *pred) const
{
   Instruction *br = h->getExit();
   if (!br || br->op != OP_BRA || !br->isPredicated() || !br->asFlow() || br->asFlow()->indirect ||
       br->asFlow()->absolute || h->cfg.outgoingCount() != 2)
      return -1;
   BasicBlock *succ[2] = { br->asFlow()->target.bb, NULL };
   for (Graph::EdgeIterator ei = h->cfg.outgoing(); !ei.end(); ei.next())
      if (BasicBlock::get(ei.getNode()) != succ[0])
         succ[1] = BasicBlock::get(ei.getNode());
   if (!succ[0] || !succ[1])
      return -1;
   for (int k = 0; k < 2; ++k) {
      if (succ[k] == j) {
         if (pred == h)
            return k;
      } else if (succ[k]->cfg.incidentCount() == 1 && pred->dominatedBy(succ[k])) {
         return k;
      }
   }
   return -1;
}

bool
DomCSE::phisEquivalent(Instruction *a, Instruction *b, int depth)
{
   BasicBlock *ja = a->bb, *jb = b->bb;
   if (a->dType != b->dType || !a->srcExists(1) || a->srcExists(2) || !b->srcExists(1) || b->srcExists(2) ||
       a->defExists(1) || b->defExists(1) || ja->cfg.incidentCount() != 2 || jb->cfg.incidentCount() != 2)
      return false;
   if (ja == jb)
      return equivalent(a->getSrc(0), b->getSrc(0), depth) && equivalent(a->getSrc(1), b->getSrc(1), depth);
   BasicBlock *ha = ja->idom(), *hb = jb->idom();
   if (!ha || !hb)
      return false;
   Instruction *bra = ha->getExit(), *brb = hb->getExit();
   if (!bra || !brb || bra->op != OP_BRA || brb->op != OP_BRA || !bra->isPredicated() || !brb->isPredicated() ||
       bra->cc != brb->cc || bra->sType != brb->sType ||
       !equivalent(bra->getPredicate(), brb->getPredicate(), depth))
      return false;
   int sa[2], sb[2], n = 0;
   for (Graph::EdgeIterator ei = ja->cfg.incident(); !ei.end() && n < 2; ei.next(), ++n)
      sa[n] = side(ha, ja, BasicBlock::get(ei.getNode()));
   n = 0;
   for (Graph::EdgeIterator ei = jb->cfg.incident(); !ei.end() && n < 2; ei.next(), ++n)
      sb[n] = side(hb, jb, BasicBlock::get(ei.getNode()));
   if (sa[0] < 0 || sa[1] < 0 || sb[0] < 0 || sb[1] < 0 || sa[0] == sa[1] || sb[0] == sb[1])
      return false;
   for (int i = 0; i < 2; ++i)
      if (!equivalent(a->getSrc(i), b->getSrc(sb[0] == sa[i] ? 0 : 1), depth))
         return false;
   return true;
}

bool
DomCSE::sourcesEquivalent(Instruction *ia, Instruction *ib, int depth)
{
   int s;
   for (s = 0; ia->srcExists(s); ++s) {
      if (!ib->srcExists(s) || ia->src(s).mod != ib->src(s).mod ||
          ia->src(s).indirect[0] != ib->src(s).indirect[0] || ia->src(s).indirect[1] != ib->src(s).indirect[1])
         return false;
   }
   if (ib->srcExists(s))
      return false;
   for (s = 0; ia->srcExists(s); ++s)
      if (!equivalent(ia->getSrc(s), ib->getSrc(s), depth))
         return false;
   return true;
}

// The same pure computation, all defs (a texture fetch: whatever the write masks).
bool
DomCSE::sameComputation(Instruction *ia, Instruction *ib)
{
   if (!pure(ia) || !pure(ib))
      return false;
   const TexInstruction *ta = ia->asTex(), *tb = ib->asTex();
   if (ta || tb) {
      if (!ta || !tb || ia->op != ib->op || ia->dType != ib->dType || ia->sType != ib->sType || ia->cc != ib->cc ||
          ia->subOp != ib->subOp || ia->saturate != ib->saturate || ia->rnd != ib->rnd || ia->ftz != ib->ftz ||
          ia->dnz != ib->dnz || ia->cache != ib->cache || ia->mask != ib->mask)
         return false;
      auto texa = ta->tex, texb = tb->tex;
      texa.mask = texb.mask = 0;
      if (memcmp(&texa, &texb, sizeof(texa)))
         return false;
   } else {
      if (!ia->isActionEqual(ib))
         return false;
      int d;
      for (d = 0; ia->defExists(d); ++d)
         if (!ib->defExists(d) || ia->getDef(d)->reg.file != ib->getDef(d)->reg.file ||
             ia->getDef(d)->reg.size != ib->getDef(d)->reg.size)
            return false;
      if (ib->defExists(d))
         return false;
   }
   return sourcesEquivalent(ia, ib, 0);
}

bool
DomCSE::instructionsEquivalent(Instruction *ia, Instruction *ib, Value *a, Value *b, int depth)
{
   if (!pure(ia) || !pure(ib))
      return false;
   const TexInstruction *ta = ia->asTex(), *tb = ib->asTex();
   if (ta || tb) {
      if (!ta || !tb || ia->op != ib->op || ia->dType != ib->dType || ia->sType != ib->sType || ia->cc != ib->cc ||
          ia->subOp != ib->subOp || ia->saturate != ib->saturate || ia->rnd != ib->rnd || ia->ftz != ib->ftz ||
          ia->dnz != ib->dnz || ia->cache != ib->cache || ia->mask != ib->mask)
         return false;
      auto texa = ta->tex, texb = tb->tex;
      texa.mask = texb.mask = 0;
      if (memcmp(&texa, &texb, sizeof(texa)) || texComponent(ta, a) < 0 || texComponent(ta, a) != texComponent(tb, b))
         return false;
   } else {
      if (!ia->isActionEqual(ib))
         return false;
      int d;
      for (d = 0; ia->defExists(d); ++d) {
         if (!ib->defExists(d))
            return false;
         if ((ia->getDef(d) == a) != (ib->getDef(d) == b))
            return false;
      }
      if (ib->defExists(d))
         return false;
   }
   return sourcesEquivalent(ia, ib, depth);
}

bool
DomCSE::equivalent(Value *a, Value *b, int depth)
{
   if (a == b)
      return true;
   if (!a || !b)
      return false;
   if (!a->asLValue() || !b->asLValue())
      return !a->asLValue() && !b->asLValue() && a->equals(b, true);
   if (a->reg.file != b->reg.file || a->reg.size != b->reg.size || depth > 64)
      return false;
   const std::pair<Value *, Value *> key(a, b);
   auto it = memo.find(key);
   if (it != memo.end())
      return it->second;
   memo[key] = false;  // no cycles without loops; a cycle would read "not equivalent"
   Instruction *ia = a->getInsn(), *ib = b->getInsn();
   bool eq = false;
   if (ia && ib && ia != ib) {
      if (ia->op == OP_PHI && ib->op == OP_PHI)
         eq = !loops && phisEquivalent(ia, ib, depth + 1);
      else if (ia->op != OP_PHI && ib->op != OP_PHI)
         eq = instructionsEquivalent(ia, ib, a, b, depth + 1);
   }
   memo[key] = eq;
   return eq;
}

// The def of a texture instruction that holds component c, added (the write mask widened) when it has none.
Value *
DomCSE::texDef(TexInstruction *t, int c)
{
   const int pos = util_bitcount(t->tex.mask & ((1u << c) - 1));
   if (t->tex.mask & (1 << c))
      return t->getDef(pos);
   const int n = util_bitcount(t->tex.mask);
   for (int d = n; d > pos; --d)
      t->setDef(d, t->getDef(d - 1));
   LValue *v = new_LValue(func, FILE_GPR);
   v->reg.size = t->getDef(0)->reg.size;
   t->setDef(pos, v);
   t->tex.mask |= 1 << c;
   return v;
}

void
DomCSE::visitBlock(BasicBlock *bb)
{
   Instruction *ir, *next;
   memo.clear();
   if (!loops) {
      for (ir = bb->getPhi(); ir && ir->op == OP_PHI; ir = next) {
         next = ir->next;
         if (ir->defExists(1) || !ir->srcExists(1) || ir->srcExists(2))
            continue;
         Instruction *twin = NULL;
         for (BasicBlock *d = bb->idom(); d && !twin; d = d->idom())
            for (Instruction *pk = d->getPhi(); pk && pk->op == OP_PHI; pk = pk->next)
               if (pk->dType == ir->dType && equivalent(pk->getDef(0), ir->getDef(0), 0)) {
                  twin = pk;
                  break;
               }
         if (twin) {
            nv50_ir_banjo_acts(32);  // port 1941
            ir->def(0).replace(twin->getDef(0), false);
            delete_Instruction(prog, ir);
            ++replaced;
         }
      }
   }
   for (ir = bb->getEntry(); ir; ir = next) {
      next = ir->next;
      if (!pure(ir))
         continue;
      const uint64_t h = instructionHash(ir);
      Instruction *twin = NULL;
      if (replaceable(ir) && !ir->defExists(4)) {
         auto range = table.equal_range(h);
         for (auto it = range.first; it != range.second; ++it) {
            Instruction *ik = it->second;
            if ((ik->bb == bb || bb->dominatedBy(ik->bb)) && sameComputation(ik, ir)) {
               twin = ik;
               break;
            }
         }
      }
      if (!twin) {
         table.emplace(h, ir);
         continue;
      }
      nv50_ir_banjo_acts(32);  // port 1941: before the twin's write mask may be widened (texDef)
      if (TexInstruction *tr = ir->asTex()) {
         Value *defs[4] = { NULL, NULL, NULL, NULL };
         int d = 0;
         for (int c = 0; c < 4; ++c)
            if (tr->tex.mask & (1 << c))
               defs[d++] = texDef(twin->asTex(), c);
         for (d = 0; ir->defExists(d); ++d)
            ir->def(d).replace(defs[d], false);
      } else {
         for (int d = 0; ir->defExists(d); ++d)
            ir->def(d).replace(twin->getDef(d), false);
      }
      delete_Instruction(prog, ir);
      ++replaced;
   }
}

bool
DomCSE::visit(Function *fn)
{
   if (!fn->domTree)
      return true;
   loops = false;
   for (IteratorRef it = fn->cfg.iteratorDFS(true); !it->end() && !loops; it->next()) {
      BasicBlock *b = BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get()));
      for (Graph::EdgeIterator ei = b->cfg.outgoing(); !ei.end(); ei.next())
         if (ei.getType() == Graph::Edge::BACK)
            loops = true;
   }
   table.clear();
   hashes.clear();
   for (IteratorRef it = fn->domTree->iteratorDFS(true); !it->end(); it->next())
      visitBlock(BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get())));
   return true;
}

// =============================================================================

// banjo-nx (2026-10-18, banjo flag 256): no reconvergence point (JOINAT / JOIN: Maxwell's SSY / SYNC) around an
// if / else whose condition is the same for every thread of a warp: one computed from constant buffers and
// immediates only (the game's shaders branch on the constant buffers' feature bits, the texture array flags, the
// fog and light switches). Such a branch cannot diverge; the pair is two instructions and a stack entry each time.
class UniformJoins : public Pass
{
private:
   virtual bool visit(BasicBlock *);
   bool uniform(Value *, int depth);
   bool uniformPhiPaths(const Instruction *phi, int depth);  // dmc_devil-nx (banjo flag 4194304)
   std::unordered_map<Value *, bool> memo;
public:
   unsigned removed = 0;
};

// dmc_devil-nx (e3cbf45e, its UniformJoins OP_PHI case "with strict idom path proof"): whether every block from the
// phi's immediate dominator to its block that has more than one successor ends in a branch on a uniform predicate, so
// that every thread arrives by the same edge. A block with no predecessor, more than 32 blocks or a branch that is not
// a predicated OP_BRA: false (not uniform).
bool
UniformJoins::uniformPhiPaths(const Instruction *phi, int depth)
{
   const BasicBlock *phiBB = phi->bb;
   BasicBlock *idBB = phiBB ? phiBB->idom() : NULL;
   if (!phiBB || !idBB)
      return false;
   std::vector<const BasicBlock *> work;
   std::unordered_map<const BasicBlock *, bool> visited;
   visited[phiBB] = true;
   for (Graph::EdgeIterator ei = phiBB->cfg.incident(); !ei.end(); ei.next()) {
      const BasicBlock *p = BasicBlock::get(ei.getNode());
      if (!p)
         return false;
      if (p != idBB && !visited.count(p)) {
         visited[p] = true;
         work.push_back(p);
      }
   }
   while (!work.empty()) {
      if (visited.size() > 32)
         return false;
      const BasicBlock *cur = work.back();
      work.pop_back();
      if (cur->cfg.outgoingCount() > 1) {
         Instruction *ex = cur->getExit();
         if (!ex || ex->op != OP_BRA || !ex->isPredicated() || !uniform(ex->getPredicate(), depth + 1))
            return false;
      }
      bool hasPred = false;
      for (Graph::EdgeIterator pe = cur->cfg.incident(); !pe.end(); pe.next()) {
         hasPred = true;
         const BasicBlock *pr = BasicBlock::get(pe.getNode());
         if (!pr)
            return false;
         if (pr != idBB && !visited.count(pr)) {
            visited[pr] = true;
            work.push_back(pr);
         }
      }
      if (!hasPred)
         return false;
   }
   if (idBB->cfg.outgoingCount() > 1) {
      Instruction *ex = idBB->getExit();
      if (!ex || ex->op != OP_BRA || !ex->isPredicated() || !uniform(ex->getPredicate(), depth + 1))
         return false;
   }
   return true;
}

bool
UniformJoins::uniform(Value *v, int depth)
{
   if (!v)
      return false;
   if (v->asImm())
      return true;
   if (v->asSym())
      return v->reg.file == FILE_MEMORY_CONST || v->reg.file == FILE_IMMEDIATE;
   if (!v->asLValue() || depth > 48)
      return false;
   auto it = memo.find(v);
   if (it != memo.end())
      return it->second;
   memo[v] = false;
   Instruction *i = v->getInsn();
   bool u = false;
   if (i && !i->isPredicated() && !i->asFlow() && !i->asTex()) {
      switch (i->op) {
      case OP_LOAD:
         u = i->src(0).getFile() == FILE_MEMORY_CONST;
         break;
      case OP_MOV: case OP_SPLIT: case OP_MERGE:
      case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_MOD: case OP_MAD: case OP_FMA: case OP_SAD:
      case OP_SHLADD: case OP_XMAD: case OP_ABS: case OP_NEG: case OP_NOT: case OP_AND: case OP_OR: case OP_XOR:
      case OP_SHL: case OP_SHR: case OP_MAX: case OP_MIN: case OP_SAT: case OP_CEIL: case OP_FLOOR: case OP_TRUNC:
      case OP_CVT: case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SET: case OP_SELP: case OP_SLCT:
      case OP_RCP: case OP_RSQ: case OP_LG2: case OP_SIN: case OP_COS: case OP_EX2: case OP_EXP: case OP_LOG:
      case OP_PRESIN: case OP_PREEX2: case OP_SQRT: case OP_POW:
      case OP_POPCNT: case OP_INSBF: case OP_EXTBF: case OP_BFIND: case OP_PERMT:
         u = true;
         break;
      case OP_PHI:
         // dmc_devil-nx (e3cbf45e, its #39, banjo flag 4194304): a phi of uniform values is uniform when every thread
         // reaches its block by the same edge: each block between its immediate dominator and it that branches (and the
         // dominator itself) branches on a uniform predicate (at most 32 blocks looked at); its sources are checked by
         // the loop below as any operation's. Without the flag: not uniform, as before.
         if (banjoFlags & 4194304u)
            u = uniformPhiPaths(i, depth);
         break;
      default:
         break;
      }
      for (int s = 0; u && i->srcExists(s); ++s)
         u = uniform(i->getSrc(s), depth + 1);
   }
   memo[v] = u;
   return u;
}

bool
UniformJoins::visit(BasicBlock *bb)
{
   Instruction *jat = bb->joinAt;
   Instruction *br = bb->getExit();
   if (!jat || !jat->asFlow() || !br || br->op != OP_BRA || !br->isPredicated() || !uniform(br->getPredicate(), 0))
      return true;
   BasicBlock *conv = jat->asFlow()->target.bb;
   if (!conv || !conv->getEntry() || conv->getEntry()->op != OP_JOIN)
      return true;
   delete_Instruction(prog, conv->getEntry());
   bb->joinAt = NULL;
   delete_Instruction(prog, jat);
   ++removed;
   return true;
}

// =============================================================================

// banjo-nx (2026-10-19, banjo flag 512): each texture fetch as early in its block as its sources allow. uam issues a
// fetch where the GLSL has it, mostly just before its result is used, so a warp waits out each fetch's latency on its
// own; moved up to just after its coordinates are computed, the fetches of a block go out together and their latencies
// overlap each other and the arithmetic between. Not past another texture or surface operation (they keep their
// order), a discard, a store, a barrier, a phi or a fixed or flow instruction. Pure reordering: the same results. The
// results live longer: DekoCompiler::CompileBest also compiles a pixel shader without it and keeps the one with fewer
// registers in steps of 8. Off by default (measured 2026-10-19: the game's fetches follow their coordinates' arithmetic,
// so the fur shader's 21 fetches move by a few instructions at most).
class TexCluster : public Pass
{
private:
   virtual bool visit(BasicBlock *);
   static bool barrier(const Instruction *);
public:
   unsigned moved = 0;
};

bool
TexCluster::barrier(const Instruction *i)
{
   if (i->op == OP_PHI || i->fixed || i->asFlow() || isTextureOp(i->op) || isSurfaceOp(i->op))
      return true;
   switch (i->op) {
   case OP_DISCARD: case OP_STORE: case OP_ATOM: case OP_EXPORT: case OP_EMIT: case OP_RESTART:
   case OP_BAR: case OP_MEMBAR: case OP_TEXBAR: case OP_CALL: case OP_QUADON: case OP_QUADPOP:
   case OP_SUSTB: case OP_SUSTP: case OP_SUREDB: case OP_SUREDP:
      return true;
   default:
      return false;
   }
}

bool
TexCluster::visit(BasicBlock *bb)
{
   Instruction *next;
   for (Instruction *i = bb->getEntry(); i; i = next) {
      next = i->next;
      if (!isTextureOp(i->op) || i->fixed || i->isPredicated() || !i->defExists(0))
         continue;
      Instruction *pos = i->prev;
      while (pos && !barrier(pos)) {
         bool feeds = false;
         for (int s = 0; i->srcExists(s) && !feeds; ++s)
            feeds = i->getSrc(s)->getInsn() == pos;
         if (feeds)
            break;
         pos = pos->prev;
      }
      if (pos == i->prev)
         continue;
      nv50_ir_banjo_acts(512);  // port 1941
      bb->remove(i);
      if (pos)
         bb->insertAfter(pos, i);
      else
         bb->insertHead(i);
      ++moved;
   }
   return true;
}

// Port 163 (from fnxf_xiii, its notes of 2026-10-21 to 11-17): the register pressure passes. Off by default (banjo
// flags 2048 and up: plume_deko3d's uamFlags, banjo_deko3d_uam_pressure).
// Port 163 (from fnxf_xiii's fix of 2026-11-17, extended here): a definition in a register fixed before allocation (a
// fragment shader's colour outputs: the "mov $rN" before EXIT). Nothing reads those registers as far as the allocator
// sees (the hardware does at EXIT), so an instruction placed after one could be given its register and overwrite the
// output. fnxf_xiii: 24 pixel variants of 12 shaders came out that way under PressureSink (flags 2048 + 8192 + 65536).
// None of the moving passes places a new definition after one: PressureSink stops its scan there (fnxf_xiii's fix),
// and here also PressureHoist never moves one up, GlobalSink inserts in front of one, and Remat makes no copy after one.
static bool banjoWritesFixedGpr(const Instruction *j)
{
   for (int d = 0; j->defExists(d); ++d) {
      const Value *v = j->getDef(d);
      if (v && v->reg.file == FILE_GPR && v->reg.data.id >= 0)
         return true;
   }
   return false;
}

// fnxf_xiii (2026-10-21, banjo flag 2048; 4096: texture fetches too): each value computed as late as its first use
// allows, when that shortens what is live. uam keeps the GLSL's order, and the translated Xbox 360 code computes values
// early (its compiler scheduled for its own 128-register file): a value computed long before its use holds a register
// all the way. An instruction whose only uses are later in its block moves to just before the first of them, when none
// of its sources ends there (every source is used again at or after the new place, or outside the block): its result
// lives shorter and no source lives longer. Bottom-up, so a chain feeding one use moves down with it. Pure
// reordering of pure operations: the same results. (A SPIR-V round trip of the same GLSL, whose output computes each
// expression at its use, was measured at ~6 registers fewer on the shaders above 56; this is the part of it uam can do.)
class PressureSink : public Pass
{
private:
   virtual bool visit(BasicBlock *);
   bool movable(const Instruction *) const;
   static bool usesValue(const Instruction *, const Value *);
   static bool crossLane(const Instruction *i)
   {
      return isTextureOp(i->op) || i->op == OP_DFDX || i->op == OP_DFDY || i->op == OP_QUADOP ||
             i->op == OP_SHFL || i->op == OP_VOTE;
   }
public:
   static bool isCrossLane(const Instruction *i) { return crossLane(i); }
   bool textures = false;
   bool passTextures = false;
   bool allowNeutral = false;
   unsigned moved = 0;
   bool canMove(const Instruction *i) const { return movable(i); }
   // what i may not be moved above (PressureHoist): for a load, what writes memory; for what reads other lanes,
   // nothing (above a discard more lanes are alive); a texture fetch keeps its place among the others
   bool stopsHoist(const Instruction *i, const Instruction *j) const
   {
      if (j->fixed || j->asFlow() || j->op == OP_CALL || j->op == OP_BAR || j->op == OP_MEMBAR)
         return true;
      if (isTextureOp(i->op) && (isTextureOp(j->op) || isSurfaceOp(j->op)))
         return true;
      return false;
   }
};

bool
PressureSink::usesValue(const Instruction *i, const Value *v)
{
   for (int s = 0; i->srcExists(s); ++s) {
      if (i->getSrc(s) == v)
         return true;
      // an indirect source's address
      const ValueRef &r = i->src(s);
      if (r.isIndirect(0) && i->getIndirect(s, 0) == v)
         return true;
      if (r.isIndirect(1) && i->getIndirect(s, 1) == v)
         return true;
   }
   for (int d = 0; i->defExists(d); ++d) {
      // a predicate or carry the instruction also reads is a source; a def is never one
   }
   if (i->predSrc >= 0 && i->getSrc(i->predSrc) == v)
      return true;
   if (i->flagsSrc >= 0 && i->getSrc(i->flagsSrc) == v)
      return true;
   return false;
}

bool
PressureSink::movable(const Instruction *i) const
{
   if (i->op == OP_PHI || i->op == OP_UNION || i->fixed || i->asFlow() || i->isPredicated() || i->join || i->exit)
      return false;
   if (!i->defExists(0) || i->defExists(1) || i->flagsDef >= 0)
      return false;
   if (i->getDef(0)->reg.file != FILE_GPR)
      return false;
   // SSA only (banjo 2026-10-22): its result and its register sources defined once, so no other definition is
   // passed on the way
   if (i->getDef(0)->defs.size() != 1)
      return false;
   for (int s = 0; i->srcExists(s); ++s) {
      const Value *v = i->getSrc(s);
      if (v && v->reg.file == FILE_GPR && v->defs.size() > 1)
         return false;
      const ValueRef &r = i->src(s);
      for (int d = 0; d < 2; ++d)
         if (r.isIndirect(d) && i->getIndirect(s, d)->defs.size() > 1)
            return false;
   }
   if (isTextureOp(i->op)) {
      if (!textures)
         return false;
      // offsets that are registers are sources usesValue does not see; immediates are fine (banjo 2026-10-22)
      const TexInstruction *t = i->asTex();
      for (int k = 0; k < t->tex.useOffsets; ++k)
         for (int c = 0; c < 3; ++c)
            if (t->offset[k][c].get() && !t->offset[k][c].get()->inFile(FILE_IMMEDIATE))
               return false;
      return true;
   }
   if (isSurfaceOp(i->op))
      return false;
   switch (i->op) {
   case OP_DISCARD: case OP_STORE: case OP_ATOM: case OP_EXPORT: case OP_EMIT: case OP_RESTART:
   case OP_BAR: case OP_MEMBAR: case OP_TEXBAR: case OP_CALL: case OP_QUADON: case OP_QUADPOP:
   case OP_SUSTB: case OP_SUSTP: case OP_SUREDB: case OP_SUREDP: case OP_RDSV: case OP_WRSV:
   case OP_SHFL: case OP_VOTE: case OP_PFETCH: case OP_AFETCH: case OP_SELP: case OP_CCTL:
      return false;
   case OP_LOAD:
      // constant buffers and shader inputs only (nothing writes them while the shader runs)
      return i->src(0).getFile() == FILE_MEMORY_CONST || i->src(0).getFile() == FILE_SHADER_INPUT;
   default:
      return true;
   }
}

bool
PressureSink::visit(BasicBlock *bb)
{
   Instruction *prev;
   for (Instruction *i = bb->getExit(); i; i = prev) {
      prev = i->prev;
      if (!movable(i))
         continue;
      Value *def = i->getDef(0);
      if (def->uses.empty())
         continue;
      // every use in this block (not a phi: a phi's use is on the edge into another block)
      bool local = true;
      for (ValueRef *u : def->uses) {
         const Instruction *ui = u->getInsn();
         if (!ui || ui->bb != bb || ui->op == OP_PHI) {
            local = false;
            break;
         }
      }
      if (!local)
         continue;
      // the first use after it, and nothing on the way that the instruction may not pass
      Instruction *first = nullptr;
      for (Instruction *j = i->next; j; j = j->next) {
         if (usesValue(j, def)) {
            first = j;
            break;
         }
         // a texture fetch keeps its place among the other texture and surface operations (passTextures: only the
         // surface ones; fetches only read)
         if (isTextureOp(i->op) && ((isTextureOp(j->op) && !passTextures) || isSurfaceOp(j->op)))
            break;
         // what reads other lanes (derivatives, quad operations, a fetch's implicit level of detail) stays before a
         // discard: after it the discarded lanes' values are gone
         if (j->op == OP_DISCARD && crossLane(i))
            break;
         if (j->op == OP_PHI)
            break;
         // Port 163 (fnxf_xiii's fix of 2026-11-17): nothing sinks past a write of a fixed register (the colour
         // outputs; banjoWritesFixedGpr).
         // renut-ultimate (2026-12-18): UAM_TEST_HOIST_FIXED (the PC tool's test only) takes this guard away too
         static const bool testUnguarded = uam_test_env("UAM_TEST_HOIST_FIXED") != nullptr;
         if (banjoWritesFixedGpr(j) && !testUnguarded)
            break;
      }
      if (!first || first == i->next)
         continue;
      // what moving it costs: the registers of the sources that would end later (each is used again at or after the
      // new place, or lives on past the block, or it ends here and lives longer), against its own result's
      unsigned extended = 0;
      for (int s = 0; i->srcExists(s); ++s) {
         const Value *v = i->getSrc(s);
         if (!v || v->reg.file != FILE_GPR || v->inFile(FILE_IMMEDIATE))
            continue;
         bool alive = false;
         for (ValueRef *u : v->uses) {
            const Instruction *ui = u->getInsn();
            if (!ui || ui == i)
               continue;
            if (ui->bb != bb || ui->op == OP_PHI) {
               alive = true;
               break;
            }
         }
         if (!alive) {
            for (const Instruction *j = first; j; j = j->next) {
               if (usesValue(j, v)) {
                  alive = true;
                  break;
               }
            }
         }
         if (!alive) {
            bool counted = false;  // a source read twice counts once
            for (int t = 0; t < s && !counted; ++t)
               counted = i->getSrc(t) == v;
            if (!counted)
               extended += (v->reg.size + 3) / 4;
         }
      }
      // fewer: a gain; as many (allowNeutral): no loss, and the sources' own producers can follow it down
      const unsigned own = (def->reg.size + 3) / 4;
      if (extended > own || (extended == own && !allowNeutral))
         continue;
      bb->remove(i);
      bb->insertBefore(first, i);
      ++moved;
   }
   return true;
}

// fnxf_xiii (2026-10-21, banjo flag 16384; 32768: also when it is even): PressureSink's other half. An instruction that
// is the last reader of some of its sources moves up to just after the last of its sources is computed, when the
// sources it ends that way take more registers than its result: they end sooner and only its result lives longer.
// Top-down, so a chain that consumes values as they come moves up with them.
class PressureHoist : public Pass
{
private:
   virtual bool visit(BasicBlock *);
public:
   PressureSink *rules = nullptr;
   bool allowNeutral = false;
   unsigned moved = 0;
};

bool
PressureHoist::visit(BasicBlock *bb)
{
   Instruction *next;
   for (Instruction *i = bb->getEntry(); i; i = next) {
      next = i->next;
      if (i->op == OP_PHI || !rules->canMove(i))
         continue;
      // Port 163: a fixed register's write is not moved up: what follows it could be given its register
      // (banjoWritesFixedGpr; fnxf_xiii's PressureHoist moved it with 32768).
      // renut-ultimate (2026-12-18): UAM_TEST_HOIST_FIXED set (the PC tool's test only) takes this guard away, as in the
      // uam the user's report came from, so the colour-output check after allocation can be seen to catch it.
      static const bool testUnguarded = uam_test_env("UAM_TEST_HOIST_FIXED") != nullptr;
      if (banjoWritesFixedGpr(i) && !testUnguarded)
         continue;
      // the earliest place: after the last instruction of this block that computes one of its sources (or after the
      // block's phis), and not above a barrier for what may not pass one
      Instruction *after = nullptr;  // insert after this (null: at the head, after the phis)
      for (Instruction *j = i->prev; j; j = j->prev) {
         bool feeds = false;
         for (int d = 0; j->defExists(d) && !feeds; ++d) {
            for (int s = 0; i->srcExists(s) && !feeds; ++s)
               feeds = i->getSrc(s) == j->getDef(d);
         }
         if (feeds || j->op == OP_PHI || rules->stopsHoist(i, j)) {
            after = j;
            break;
         }
      }
      if (after == i->prev)
         continue;
      Instruction *from = after ? after->next : bb->getEntry();
      // the registers of the sources it ends: every other use of them is before the new place, in this block
      unsigned ended = 0;
      for (int s = 0; i->srcExists(s); ++s) {
         const Value *v = i->getSrc(s);
         if (!v || v->reg.file != FILE_GPR)
            continue;
         bool seen = false;
         for (int t = 0; t < s && !seen; ++t)
            seen = i->getSrc(t) == v;
         if (seen)
            continue;
         bool ends = true;
         for (ValueRef *u : v->uses) {
            const Instruction *ui = u->getInsn();
            if (!ui || ui == i)
               continue;
            if (ui->bb != bb || ui->op == OP_PHI) {
               ends = false;
               break;
            }
            // a use between the new place and the old one: the source lives on there anyway
            for (const Instruction *j = from; j && j != i; j = j->next) {
               if (j == ui) {
                  ends = false;
                  break;
               }
            }
            if (!ends)
               break;
         }
         if (ends)
            ended += (v->reg.size + 3) / 4;
      }
      const unsigned own = (i->getDef(0)->reg.size + 3) / 4;
      if (ended < own || (ended == own && !allowNeutral))
         continue;
      bb->remove(i);
      if (after)
         bb->insertAfter(after, i);
      else
         bb->insertHead(i);
      ++moved;
   }
   return true;
}

// =============================================================================

// Remove computations of unused values.
class DeadCodeElim : public Pass
{
public:
   bool buryAll(Program *);

private:
   virtual bool visit(BasicBlock *);

   void checkSplitLoad(Instruction *ld); // for partially dead loads

   unsigned int deadCount;
};

bool
DeadCodeElim::buryAll(Program *prog)
{
   do {
      deadCount = 0;
      if (!this->run(prog, false, false))
         return false;
   } while (deadCount);

   return true;
}

bool
DeadCodeElim::visit(BasicBlock *bb)
{
   Instruction *prev;

   for (Instruction *i = bb->getExit(); i; i = prev) {
      prev = i->prev;
      if (i->isDead()) {
         ++deadCount;
         delete_Instruction(prog, i);
      } else
      if (i->defExists(1) &&
          i->subOp == 0 &&
          (i->op == OP_VFETCH || i->op == OP_LOAD)) {
         checkSplitLoad(i);
      } else
      if (i->defExists(0) && !i->getDef(0)->refCount()) {
         if (i->op == OP_ATOM ||
             i->op == OP_SUREDP ||
             i->op == OP_SUREDB) {
            i->setDef(0, NULL);
            if (i->op == OP_ATOM && i->subOp == NV50_IR_SUBOP_ATOM_EXCH) {
               i->cache = CACHE_CV;
               i->op = OP_STORE;
               i->subOp = 0;
            }
         } else if (i->op == OP_LOAD && i->subOp == NV50_IR_SUBOP_LOAD_LOCKED) {
            i->setDef(0, i->getDef(1));
            i->setDef(1, NULL);
         }
      }
   }
   return true;
}

// Each load can go into up to 4 destinations, any of which might potentially
// be dead (i.e. a hole). These can always be split into 2 loads, independent
// of where the holes are. We find the first contiguous region, put it into
// the first load, and then put the second contiguous region into the second
// load. There can be at most 2 contiguous regions.
//
// Note that there are some restrictions, for example it's not possible to do
// a 64-bit load that's not 64-bit aligned, so such a load has to be split
// up. Also hardware doesn't support 96-bit loads, so those also have to be
// split into a 64-bit and 32-bit load.
void
DeadCodeElim::checkSplitLoad(Instruction *ld1)
{
   Instruction *ld2 = NULL; // can get at most 2 loads
   Value *def1[4];
   Value *def2[4];
   int32_t addr1, addr2;
   int32_t size1, size2;
   int d, n1, n2;
   uint32_t mask = 0xffffffff;

   for (d = 0; ld1->defExists(d); ++d)
      if (!ld1->getDef(d)->refCount() && ld1->getDef(d)->reg.data.id < 0)
         mask &= ~(1 << d);
   if (mask == 0xffffffff)
      return;

   addr1 = ld1->getSrc(0)->reg.data.offset;
   n1 = n2 = 0;
   size1 = size2 = 0;

   // Compute address/width for first load
   for (d = 0; ld1->defExists(d); ++d) {
      if (mask & (1 << d)) {
         if (size1 && (addr1 & 0x7))
            break;
         def1[n1] = ld1->getDef(d);
         size1 += def1[n1++]->reg.size;
      } else
      if (!n1) {
         addr1 += ld1->getDef(d)->reg.size;
      } else {
         break;
      }
   }

   // Scale back the size of the first load until it can be loaded. This
   // typically happens for TYPE_B96 loads.
   while (n1 &&
          !prog->getTarget()->isAccessSupported(ld1->getSrc(0)->reg.file,
                                                typeOfSize(size1))) {
      size1 -= def1[--n1]->reg.size;
      d--;
   }

   // Compute address/width for second load
   for (addr2 = addr1 + size1; ld1->defExists(d); ++d) {
      if (mask & (1 << d)) {
         assert(!size2 || !(addr2 & 0x7));
         def2[n2] = ld1->getDef(d);
         size2 += def2[n2++]->reg.size;
      } else if (!n2) {
         assert(!n2);
         addr2 += ld1->getDef(d)->reg.size;
      } else {
         break;
      }
   }

   // Make sure that we've processed all the values
   for (; ld1->defExists(d); ++d)
      assert(!(mask & (1 << d)));

   updateLdStOffset(ld1, addr1, func);
   ld1->setType(typeOfSize(size1));
   for (d = 0; d < 4; ++d)
      ld1->setDef(d, (d < n1) ? def1[d] : NULL);

   if (!n2)
      return;

   ld2 = cloneShallow(func, ld1);
   // banjo-nx (2026-10-20, SASRT's report): Instruction::clone copies the sources but not their indirect indices, so
   // the second load lost its address (a global load without one: emitLDG read a null address). Banjo flag 1024's
   // 128-bit row loads split here when a middle word is dead.
   for (int s = 0; ld1->srcExists(s); ++s) {
      ld2->src(s).indirect[0] = ld1->src(s).indirect[0];
      ld2->src(s).indirect[1] = ld1->src(s).indirect[1];
   }
   updateLdStOffset(ld2, addr2, func);
   ld2->setType(typeOfSize(size2));
   for (d = 0; d < 4; ++d)
      ld2->setDef(d, (d < n2) ? def2[d] : NULL);

   ld1->bb->insertAfter(ld1, ld2);
}

// =============================================================================

// Tries to improve dual issueing trivially
//
// the PASS checks for every instruction A,B with A->next == B and
// !canDualIssue(A,B), if there is a Instruction C in the same BB which can be
// moved between A and B and canDualIssue(A,C) is true
class PostRADualIssue : public Pass
{
private:
   virtual bool visit(BasicBlock *);
};

static bool
isChainedCommutationLegal(Instruction *a, Instruction *b)
{
   Instruction *it = b->prev;
   do {
      if (!it->isCommutationLegal(b))
         return false;
      it = it->prev;
   } while (it != a);
   return true;
}

bool
PostRADualIssue::visit(BasicBlock *bb)
{
   const Target *target = prog->getTarget();
   Instruction *i, *next, *check;

   for (i = bb->getEntry(); i; i = next) {
      next = i->next;

      if (!next || next->fixed || next->join || next->asFlow() || target->canDualIssue(i, next))
         continue;

      for (check = next->next; check; check = check->next) {
         // we can't move fixed, flow instructions and instruction marked as join
         if (!check || check->fixed || check->join || check->asFlow())
            break;

         // Port 162 (from fnxf_xiii, its uam patch 10): the pair's own test first. Both are pure, so the result is
         // the same, but the chain test walks every instruction between i and check (O(n) per candidate, O(n^3) per
         // block): fnxf_xiii measured it at 85 % of a pixel shader's compile time, for pairs that cannot dual-issue
         // anyway (Maxwell: ALU then non-ALU). The same DKSH.
         if (target->canDualIssue(i, check) && isChainedCommutationLegal(i, check)) {
            while (check->prev != i)
               bb->permuteAdjacent(check->prev, check);
            next = check;
            break;
         }
      }
   }
   return true;
}

// =============================================================================

// pgr3-nx (2026-12-15, uam patch 18): Maxwell's instructions in an order that keeps its units fed. What each takes the
// GPU, measured on the Switch (docs/pgr3-gpu-notes.md): a multiply, add, move or logic operation one clock; min, max,
// compares, selects, shifts and bit fields two, all on one unit; reciprocals, roots and every conversion four on another;
// interpolations and indexed constant loads four on a third. One of the slow ones costs no more than a fast one when the
// instructions around it are for other units, and its whole time when its neighbours need the same one; nouveau's code
// comes in runs (all interpolations first, then clamps in pairs). So: list scheduling of each stretch of a block without
// a fixed, flow, discard or joining instruction, by the longest way to the stretch's end, each unit busy for its clocks.
// Only the order changes: every read after a write, write after a read and write after a write of a register keeps its
// order (registers are already allocated), as do memory accesses when one of them writes, and exports.
class PostRASchedule : public Pass
{
private:
   virtual bool visit(BasicBlock *);
   void region(BasicBlock *, std::vector<Instruction *> &);

   enum Unit { ALU, SHIFT, SFU, INTERP, TEX, MEM, UNITS };
   struct Node {
      Instruction *i;
      Unit unit;
      int preds = 0, ready = 0, height = 0;
      bool done = false;
      std::vector<std::pair<int, int>> succs;  // node, clocks until it may start
   };
   static Unit unitOf(const Instruction *);

public:
   // clocks until a result can be read, and clocks a unit is taken, as one thread group of several sharing the units
   // sees them
   // (the Switch's best of 25 settings over PGR3's 24 heaviest pixel shaders, by their time in a frame: the latencies
   // alone; keeping a unit's clocks free as well gained nothing more)
   int latency[UNITS] = { 4, 4, 10, 10, 100, 80 };
   int busy[UNITS] = { 1, 1, 1, 1, 1, 1 };
   int mode = 0;  // bit 0: a busy unit decides only between instructions that could start at the same time; 1: the texture
                  // fetches keep their order (neighbouring taps together: the texture cache)
};

PostRASchedule::Unit
PostRASchedule::unitOf(const Instruction *i)
{
   switch (i->op) {
   case OP_MIN: case OP_MAX: case OP_SET: case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SLCT: case OP_SELP:
   case OP_SHL: case OP_SHR: case OP_SHLADD: case OP_EXTBF: case OP_INSBF: case OP_PERMT: case OP_POPCNT:
   case OP_BFIND:
      return SHIFT;
   case OP_RCP: case OP_RSQ: case OP_SQRT: case OP_LG2: case OP_EX2: case OP_SIN: case OP_COS: case OP_PRESIN:
   case OP_PREEX2: case OP_CVT: case OP_CEIL: case OP_FLOOR: case OP_TRUNC: case OP_SAT: case OP_ABS: case OP_NEG:
      return SFU;
   case OP_LINTERP: case OP_PINTERP: case OP_VFETCH: case OP_PFETCH: case OP_AFETCH: case OP_EXPORT: case OP_RDSV:
   case OP_PIXLD:
      return INTERP;
   case OP_LOAD:
      return i->src(0).getFile() == FILE_MEMORY_CONST ? INTERP : MEM;
   case OP_STORE: case OP_ATOM: case OP_CCTL: case OP_SULDB: case OP_SULDP: case OP_SUSTB: case OP_SUSTP:
   case OP_SUREDB: case OP_SUREDP:
      return MEM;
   default:
      return isTextureOp(i->op) ? TEX : ALU;
   }
}

void
PostRASchedule::region(BasicBlock *bb, std::vector<Instruction *> &list)
{
   const int n = int(list.size());
   if (n < 3)
      return;
   std::vector<Node> node(n);
   // registers as (file, unit): the last writer, the readers since
   struct Reg { int writer = -1; std::vector<int> readers; };
   std::unordered_map<uint32_t, Reg> regs;
   auto edge = [&](int from, int to, int clocks) {
      if (from == to)
         return;
      for (auto &e : node[from].succs) {
         if (e.first == to) {
            e.second = MAX2(e.second, clocks);
            return;
         }
      }
      node[from].succs.push_back({ to, clocks });
      ++node[to].preds;
   };
   const auto each = [](const Value *v, const std::function<void(uint32_t)> &f) {
      if (!v)
         return;
      const DataFile file = v->reg.file;
      if (file != FILE_GPR && file != FILE_PREDICATE && file != FILE_FLAGS)
         return;
      if (file == FILE_GPR && v->reg.data.id == 255)
         return;
      const int count = file == FILE_GPR ? MAX2(1, int(v->reg.size + 3) / 4) : 1;
      for (int k = 0; k < count; ++k)
         f(uint32_t(file) << 16 | uint32_t(v->reg.data.id + k));
   };
   int lastTex = -1;
   int lastWrite = -1, lastExport = -1;  // memory: the last write, the last export
   std::vector<int> reads;               // and the reads since that write
   for (int k = 0; k < n; ++k) {
      Instruction *i = list[k];
      node[k].i = i;
      node[k].unit = unitOf(i);
      for (int s = 0; i->srcExists(s); ++s)
         each(i->src(s).rep(), [&](uint32_t r) {
            Reg &g = regs[r];
            if (g.writer >= 0)
               edge(g.writer, k, latency[node[g.writer].unit]);
            g.readers.push_back(k);
         });
      for (int d = 0; i->defExists(d); ++d)
         each(i->def(d).rep(), [&](uint32_t r) {
            Reg &g = regs[r];
            for (int q : g.readers)
               edge(q, k, 1);
            if (g.writer >= 0)
               edge(g.writer, k, 1);
            g.writer = k;
            g.readers.clear();
         });
      if ((mode & 2) && node[k].unit == TEX) {
         if (lastTex >= 0)
            edge(lastTex, k, 1);
         lastTex = k;
      }
      if (i->op == OP_EXPORT) {
         if (lastExport >= 0)
            edge(lastExport, k, 1);
         lastExport = k;
      } else if (node[k].unit == MEM) {
         if (i->op == OP_LOAD) {
            if (lastWrite >= 0)
               edge(lastWrite, k, 1);
            reads.push_back(k);
         } else {
            for (int q : reads)
               edge(q, k, 1);
            if (lastWrite >= 0)
               edge(lastWrite, k, 1);
            lastWrite = k;
            reads.clear();
         }
      }
   }
   for (int k = n; k-- > 0;) {
      int h = 0;
      for (const auto &e : node[k].succs)
         h = MAX2(h, e.second + node[e.first].height);
      node[k].height = h;
   }
   std::vector<int> open;
   for (int k = 0; k < n; ++k)
      if (!node[k].preds)
         open.push_back(k);
   int free[UNITS] = {}, now = 0;
   Instruction *at = list[0]->prev;  // the one before the stretch
   const bool first = !at || at->op == OP_PHI;
   Instruction *anchor = first ? NULL : at;
   std::vector<int> order;
   order.reserve(n);
   while (!open.empty()) {
      int best = -1, start = 0;
      for (int q = 0; q < int(open.size()); ++q) {
         const Node &c = node[open[q]];
         const int t = (mode & 1) ? MAX2(now, c.ready) : MAX3(now, c.ready, free[c.unit]);
         if (best >= 0) {
            const Node &o = node[open[best]];
            if (t > start)
               continue;
            if (t == start) {
               const bool cb = (mode & 1) && free[c.unit] > t, ob = (mode & 1) && free[o.unit] > t;
               if (cb != ob ? cb : (c.height < o.height || (c.height == o.height && open[q] > open[best])))
                  continue;
            }
         }
         best = q;
         start = t;
      }
      const int k = open[best];
      open[best] = open.back();
      open.pop_back();
      order.push_back(k);
      node[k].done = true;
      now = start + 1;
      free[node[k].unit] = start + busy[node[k].unit];
      for (const auto &e : node[k].succs) {
         Node &t = node[e.first];
         t.ready = MAX2(t.ready, start + e.second);
         if (!--t.preds)
            open.push_back(e.first);
      }
   }
   if (int(order.size()) != n)
      return;  // (never: the edges all go forward)
   static const bool check = uam_test_env("UAM_SCHED_CHECK") != NULL;  // the PC tool: each two that depend on one another, in order
   if (check) {
      std::vector<int> place(n);
      for (int k = 0; k < n; ++k)
         place[order[k]] = k;
      int wrong = 0;
      for (int a = 0; a < n; ++a) {
         for (int c = a + 1; c < n; ++c) {
            const bool mem = node[a].unit == MEM && node[c].unit == MEM && (list[a]->op != OP_LOAD || list[c]->op != OP_LOAD);
            const bool out = list[a]->op == OP_EXPORT && list[c]->op == OP_EXPORT;
            if (place[a] > place[c] && (mem || out || !list[a]->isCommutationLegal(list[c])))
               ++wrong;
         }
      }
      fprintf(stderr, "SCHED %d instructions, %d wrong\n", n, wrong);
   }
   for (int k : order) {
      Instruction *i = node[k].i;
      if (anchor ? anchor->next != i : bb->getEntry() != i) {
         bb->remove(i);
         if (anchor)
            bb->insertAfter(anchor, i);
         else
            bb->insertBefore(bb->getEntry(), i);
      }
      anchor = i;
   }
}

bool
PostRASchedule::visit(BasicBlock *bb)
{
   std::vector<Instruction *> list;
   for (Instruction *i = bb->getEntry(), *next; i; i = next) {
      next = i->next;
      const bool stay = i->fixed || i->join || i->asFlow() || i->op == OP_DISCARD || i->op == OP_QUADON ||
                        i->op == OP_QUADPOP || i->op == OP_TEXBAR || i->op == OP_MEMBAR || i->op == OP_BAR ||
                        i->op == OP_EMIT || i->op == OP_RESTART || i->op == OP_JOIN || i->op == OP_JOINAT ||
                        i->op == OP_CALL || i->op == OP_NOP;
      if (!stay)
         list.push_back(i);
      if (stay || !next) {
         region(bb, list);
         list.clear();
      }
   }
   return true;
}

// =============================================================================

#ifdef BANJO_LDG_CHECK
// banjo-nx (2026-10-20, debug builds only): after each pass, any global load or store left without its address.
class BanjoLdgCheck : public Pass
{
public:
   const char *name = "";
private:
   virtual bool visit(BasicBlock *bb)
   {
      for (Instruction *i = bb->getEntry(); i; i = i->next) {
         if ((i->op == OP_LOAD || i->op == OP_STORE) && i->srcExists(0) &&
             i->src(0).getFile() == FILE_MEMORY_GLOBAL && !i->src(0).isIndirect(0))
            fprintf(stderr, "banjo: global %s without an address after %s (type %d, offset %d)\n",
                    i->op == OP_LOAD ? "load" : "store", name, int(i->dType), i->getSrc(0)->reg.data.offset);
      }
      return true;
   }
};
#define BANJO_LDG_AFTER(n) { BanjoLdgCheck c; c.name = #n; c.run(this, false, true); }
#else
#define BANJO_LDG_AFTER(n)
#endif

// fnxf_xiii (2026-10-22, tooling): UAM_PRESSURE_DUMP set: the point of most live GPR words after optimizeSSA, and what
// is live there (the PC tool, single-threaded). Not in the console's compiles (the variable is never set there).
struct BanjoLiveness
{
   Function *fn;
   std::vector<BasicBlock *> blocks;
   std::vector<std::vector<uint8_t>> liveIn, liveOut;
   size_t n = 0;
   // pgr3-nx (2026-12-01): false when the function is too big for the tables (build allocated nothing): the passes
   // that use them (GlobalSink, Remat; flags 65536 and 262144) leave it as it is. Both only move or copy instructions,
   // so a shader compiles to the same results without them.
   bool ok = false;

   // pgr3-nx (2026-12-01): the tables are two of blocks x values bytes, and every pass of the fixed point scanned and
   // copied whole rows. A blown-up shader (Project Gotham Racing 3's ps_96ACDB44E6073A72: 647 KB of GLSL, a switch whose
   // fall-throughs SPIRV-Cross had duplicated) asked for gigabytes: on the Switch the allocation failed and uam wrote
   // through a null pointer (Ryujinx: an invalid access at 0 under BanjoLiveness::build, the game gone at a race's load);
   // on the PC uam died. At most kCells (16 Mi) cells a table, 32 MB for the two: about 4,000 values in 4,000 blocks.
   static constexpr size_t kCells = size_t(16) << 20;

   static bool gpr(Value *v) { return v && v->asLValue() && v->reg.file == FILE_GPR; }
   static unsigned words(const Value *v) { return (v->reg.size + 3) / 4; }

   void build(Function *f)
   {
      fn = f;
      n = f->allLValues.getSize();
      for (IteratorRef it = f->cfg.iteratorCFG(); !it->end(); it->next())
         blocks.push_back(BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get())));
      static const bool stats = uam_test_env("UAM_LIVENESS_STATS") != nullptr;  // the PC tool only
      if (stats)
         fprintf(stderr, "banjo liveness: %zu blocks x %zu values = %zu cells%s\n", blocks.size(), n,
                 blocks.size() * n, blocks.size() && n > kCells / blocks.size() ? " (over the budget: skipped)" : "");
      if (blocks.empty() || n > kCells / blocks.size())
         return;  // ok stays false
      std::unordered_map<BasicBlock *, size_t> index;
      for (size_t b = 0; b < blocks.size(); ++b)
         index[blocks[b]] = b;
      liveIn.assign(blocks.size(), std::vector<uint8_t>(n, 0));
      liveOut.assign(blocks.size(), std::vector<uint8_t>(n, 0));
      ok = true;
      // pgr3-nx: the two rows of the block at hand, made once (each pass made and dropped two rows a block).
      std::vector<uint8_t> out(n, 0), in(n, 0);
      for (bool changed = true; changed;) {
         changed = false;
         for (size_t b = blocks.size(); b-- > 0;) {
            BasicBlock *bb = blocks[b];
            std::fill(out.begin(), out.end(), 0);
            for (Graph::EdgeIterator ei = bb->cfg.outgoing(); !ei.end(); ei.next()) {
               BasicBlock *s = BasicBlock::get(ei.getNode());
               auto f2 = index.find(s);
               if (f2 == index.end())
                  continue;
               const auto &in = liveIn[f2->second];
               for (size_t k = 0; k < n; ++k)
                  out[k] |= in[k];
               // the phis' sources from this edge (phi source j is the j-th incident edge's)
               int j = 0, mine = -1;
               for (Graph::EdgeIterator ii = s->cfg.incident(); !ii.end(); ii.next(), ++j)
                  if (BasicBlock::get(ii.getNode()) == bb)
                     mine = j;
               for (Instruction *p = s->getPhi(); p && p->op == OP_PHI; p = p->next) {
                  if (gpr(p->getDef(0)))
                     out[p->getDef(0)->id] = 0;
                  if (mine >= 0 && p->srcExists(mine) && gpr(p->getSrc(mine)))
                     out[p->getSrc(mine)->id] = 1;
               }
            }
            std::copy(out.begin(), out.end(), in.begin());
            for (Instruction *i = bb->getExit(); i; i = i->prev) {
               if (i->op == OP_PHI) {
                  if (gpr(i->getDef(0)))
                     in[i->getDef(0)->id] = 0;
                  continue;
               }
               for (int d = 0; i->defExists(d); ++d)
                  if (gpr(i->getDef(d)))
                     in[i->getDef(d)->id] = 0;
               for (int s = 0; i->srcExists(s); ++s) {
                  if (gpr(i->getSrc(s)))
                     in[i->getSrc(s)->id] = 1;
                  const ValueRef &r = i->src(s);
                  for (int d = 0; d < 2; ++d)
                     if (r.isIndirect(d) && gpr(i->getIndirect(s, d)))
                        in[i->getIndirect(s, d)->id] = 1;
               }
            }
            // phi defs live in from the top: they were cleared above; a phi def is defined on entry
            for (Instruction *p = bb->getPhi(); p && p->op == OP_PHI; p = p->next)
               if (gpr(p->getDef(0)))
                  in[p->getDef(0)->id] = 1;
            if (in != liveIn[b] || out != liveOut[b]) {
               liveIn[b].swap(in);
               liveOut[b].swap(out);
               changed = true;
            }
         }
      }
   }
};

// fnxf_xiii (2026-10-22, banjo flag 65536): PressureSink across blocks. An instruction whose uses are all in later
// blocks (a phi's use counts in the block it comes from) moves to the start of the nearest block that dominates them
// all, but never into a loop it is not already in: its result is no longer held through the blocks in between (or
// on the paths that do not use it), and PressureSink then moves it down to its first use there. When each of its
// register sources is alive at that block's start anyway (or the cost in registers is at most its own result's).
// Pure, per-lane operations only: not texture fetches, derivatives or other cross-lane reads (they would move into
// control flow where fewer lanes are active).
class GlobalSink
{
public:
   PressureSink *rules = nullptr;
   unsigned moved = 0;
   bool run(Function *fn);
};

bool
GlobalSink::run(Function *fn)
{
   if (!fn->domTree)
      return true;
   BanjoLiveness L;
   L.build(fn);
   const size_t nb = L.blocks.size();
   if (nb < 2 || !L.ok)  // pgr3-nx: over the tables' budget: the function stays as it is
      return true;
   std::unordered_map<BasicBlock *, size_t> index;
   for (size_t b = 0; b < nb; ++b)
      index[L.blocks[b]] = b;
   // the loops each block is in: a back edge t -> h's body is h and what reaches t without passing h
   std::vector<std::vector<uint8_t>> inLoop(nb);
   size_t nloops = 0;
   for (size_t b = 0; b < nb; ++b) {
      for (Graph::EdgeIterator ei = L.blocks[b]->cfg.outgoing(); !ei.end(); ei.next()) {
         if (ei.getType() != Graph::Edge::BACK)
            continue;
         auto h = index.find(BasicBlock::get(ei.getNode()));
         if (h == index.end())
            continue;
         const size_t loop = nloops++;
         for (auto &v : inLoop)
            v.resize(nloops, 0);
         std::vector<size_t> work{b};
         inLoop[h->second][loop] = 1;
         while (!work.empty()) {
            const size_t x = work.back();
            work.pop_back();
            if (inLoop[x][loop])
               continue;
            inLoop[x][loop] = 1;
            for (Graph::EdgeIterator pi = L.blocks[x]->cfg.incident(); !pi.end(); pi.next()) {
               auto p = index.find(BasicBlock::get(pi.getNode()));
               if (p != index.end() && !inLoop[p->second][loop])
                  work.push_back(p->second);
            }
         }
      }
   }
   for (auto &v : inLoop)
      v.resize(nloops, 0);
   auto loopsWithin = [&](size_t inner, size_t outer) {
      for (size_t l = 0; l < nloops; ++l)
         if (inLoop[inner][l] && !inLoop[outer][l])
            return false;
      return true;
   };
   // the block of a use: a phi's is the predecessor its source comes from
   auto useBlock = [&](const ValueRef *u) -> BasicBlock * {
      Instruction *ui = u->getInsn();
      if (!ui)
         return nullptr;
      if (ui->op != OP_PHI)
         return ui->bb;
      int s = 0;
      while (ui->srcExists(s) && &ui->src(s) != u)
         ++s;
      int j = 0;
      for (Graph::EdgeIterator ii = ui->bb->cfg.incident(); !ii.end(); ii.next(), ++j)
         if (j == s)
            return BasicBlock::get(ii.getNode());
      return nullptr;
   };
   auto commonDom = [](BasicBlock *a, BasicBlock *b) {
      while (!b->dominatedBy(a))
         a = a->idom();
      return a;
   };
   // blocks last to first (CFG order), each bottom-up: a chain feeding a later block follows its last member
   for (size_t bi = nb; bi-- > 0;) {
      BasicBlock *bb = L.blocks[bi];
      Instruction *prev;
      for (Instruction *i = bb->getExit(); i; i = prev) {
         prev = i->prev;
         if (!rules->canMove(i) || PressureSink::isCrossLane(i) || isTextureOp(i->op))
            continue;
         Value *def = i->getDef(0);
         if (def->uses.empty())
            continue;
         BasicBlock *target = nullptr;
         bool ok = true;
         for (ValueRef *u : def->uses) {
            BasicBlock *ub = useBlock(u);
            if (!ub || ub == bb || index.find(ub) == index.end()) {
               ok = false;
               break;
            }
            target = target ? commonDom(target, ub) : ub;
            if (!target) {
               ok = false;
               break;
            }
         }
         if (!ok || !target || target == bb || !target->dominatedBy(bb))
            continue;
         auto ti = index.find(target);
         while (target != bb && !loopsWithin(ti->second, bi)) {
            target = target->idom();
            if (!target || (ti = index.find(target)) == index.end()) {
               target = nullptr;
               break;
            }
         }
         if (!target || target == bb)
            continue;
         const auto &liveAt = L.liveIn[ti->second];
         unsigned extended = 0;
         for (int s = 0; i->srcExists(s); ++s) {
            Value *v = i->getSrc(s);
            if (!BanjoLiveness::gpr(v) || (size_t(v->id) < L.n && liveAt[v->id]))
               continue;
            bool counted = false;
            for (int t = 0; t < s && !counted; ++t)
               counted = i->getSrc(t) == v;
            if (!counted)
               extended += BanjoLiveness::words(v);
         }
         for (int s = 0; i->srcExists(s); ++s) {
            const ValueRef &r = i->src(s);
            for (int d = 0; d < 2; ++d)
               if (r.isIndirect(d) && BanjoLiveness::gpr(i->getIndirect(s, d)) &&
                   !(size_t(i->getIndirect(s, d)->id) < L.n && liveAt[i->getIndirect(s, d)->id]))
                  extended += 1;
         }
         if (extended > BanjoLiveness::words(def))
            continue;
         Instruction *pos = target->getEntry();
         // port 163: never past a fixed register's write (banjoWritesFixedGpr)
         while (pos && (pos->join || pos->op == OP_JOIN || pos->fixed) && !banjoWritesFixedGpr(pos))
            pos = pos->next;
         bb->remove(i);
         if (pos)
            target->insertBefore(pos, i);
         else
            target->insertTail(i);
         // its sources are now alive into the target
         for (int s = 0; i->srcExists(s); ++s)
            if (BanjoLiveness::gpr(i->getSrc(s)) && size_t(i->getSrc(s)->id) < L.n)
               L.liveIn[ti->second][i->getSrc(s)->id] = 1;
         ++moved;
      }
   }
   return true;
}

// fnxf_xiii (2026-10-22, banjo flag 262144): rematerialisation, for a shader above 64 registers (CompileBest's second
// try). A value that costs one instruction to compute again and reads no register that is not alive there anyway (an
// immediate or constant buffer word moved or negated into a register, an input's interpolation, whose 1/w is alive
// through the shader) is computed again just before each group of its uses that is far from where it was computed
// (another block, or more than `near` instructions on): it no longer holds a register in between. The original goes
// when no use is left (DeadCodeElim). One instruction more per group: only for the shaders whose registers it brings
// back under a step.
class Remat
{
public:
   unsigned near = 6;
   bool alu = false;  // banjo flag 524288: also one arithmetic operation whose register sources are alive there anyway
   unsigned cloned = 0;
   bool run(Function *fn);
};

bool
Remat::run(Function *fn)
{
   BanjoLiveness L;
   L.build(fn);
   if (!L.ok)  // pgr3-nx: over the tables' budget: no copies made
      return true;
   std::unordered_map<BasicBlock *, size_t> index;
   for (size_t b = 0; b < L.blocks.size(); ++b)
      index[L.blocks[b]] = b;
   std::unordered_map<const Instruction *, int> pos;
   for (BasicBlock *bb : L.blocks) {
      int k = 0;
      for (Instruction *i = bb->getFirst(); i; i = i->next)
         pos[i] = k++;
   }
   // is v alive just after instruction at (bb, position p)? (used at or after p in bb, or live out of bb)
   // (a value made after the liveness, a copy of this pass: not in it; banjo 2026-10-22, the console's crash after a
   // full pre-pass: the index read past the end of the block's set)
   auto aliveAfter = [&](Value *v, BasicBlock *bb, int p) {
      auto b = index.find(bb);
      if (b != index.end() && size_t(v->id) < L.n && L.liveOut[b->second][v->id])
         return true;
      for (ValueRef *u : v->uses) {
         const Instruction *ui = u->getInsn();
         if (ui && ui->bb == bb && pos[ui] >= p)
            return true;
      }
      return false;
   };
   std::vector<Instruction *> candidates;
   for (BasicBlock *bb : L.blocks) {
      for (Instruction *i = bb->getEntry(); i; i = i->next) {
         if (i->fixed || i->isPredicated() || i->join || i->exit || !i->defExists(0) || i->defExists(1) ||
             i->flagsDef >= 0 || i->flagsSrc >= 0 || i->getDef(0)->reg.file != FILE_GPR || i->getDef(0)->uses.size() < 1)
            continue;
         bool ok, alu = false;
         switch (i->op) {
         case OP_MOV: case OP_NEG: case OP_ABS: case OP_LINTERP: case OP_PINTERP:
            ok = true;
            break;
         case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_MIN: case OP_MAX: case OP_SLCT:
         case OP_AND: case OP_OR: case OP_XOR: case OP_SHL: case OP_SHR: case OP_SET: case OP_CVT: case OP_SAT:
            ok = alu = this->alu;
            break;
         default:
            ok = false;
         }
         int gprSrcs = 0;
         for (int s = 0; ok && i->srcExists(s); ++s) {
            const ValueRef &r = i->src(s);
            if (r.isIndirect(0) || r.isIndirect(1))
               ok = false;
            else if (r.getFile() == FILE_GPR)
               ++gprSrcs;
            else if (r.getFile() != FILE_IMMEDIATE && r.getFile() != FILE_MEMORY_CONST &&
                     r.getFile() != FILE_SHADER_INPUT)
               ok = false;
         }
         if (!ok || i->getDef(0)->defs.size() != 1)
            continue;
         for (int s = 0; ok && i->srcExists(s); ++s)
            if (BanjoLiveness::gpr(i->getSrc(s)) && i->getSrc(s)->defs.size() > 1)
               ok = false;
         if (!ok)
            continue;
         if (!alu && gprSrcs && i->op != OP_PINTERP && i->op != OP_LINTERP)
            continue;
         if (!alu && gprSrcs > 1)
            continue;
         if (alu && i->getDef(0)->reg.size != 4)
            continue;
         candidates.push_back(i);
      }
   }
   for (Instruction *i : candidates) {
      Value *def = i->getDef(0);
      // the uses, in groups: by block, in order; a use near the previous group's head joins it
      std::vector<ValueRef *> uses(def->uses.begin(), def->uses.end());
      std::sort(uses.begin(), uses.end(), [&](ValueRef *a, ValueRef *b) {
         const Instruction *x = a->getInsn(), *y = b->getInsn();
         if (x->bb != y->bb)
            return x->bb->getId() < y->bb->getId();
         return pos[x] < pos[y];
      });
      Instruction *groupHead = nullptr;
      Value *groupValue = nullptr;
      for (ValueRef *u : uses) {
         Instruction *ui = u->getInsn();
         if (!ui || ui->op == OP_PHI)
            continue;
         // port 163: no copy after a fixed register's write in its block (banjoWritesFixedGpr): the copy could be
         // given that register
         {
            bool afterFixed = false;
            for (const Instruction *j = ui->bb->getEntry(); j && j != ui && !afterFixed; j = j->next)
               afterFixed = banjoWritesFixedGpr(j);
            if (afterFixed)
               continue;
         }
         if (ui->bb == i->bb && pos[ui] > pos[i] && pos[ui] - pos[i] <= int(near))
            continue;  // close to the original: it stays
         if (groupHead && groupHead->bb == ui->bb && pos[ui] - pos[groupHead] <= int(near)) {
            u->set(groupValue);
            continue;
         }
         // its register source must be alive there anyway
         bool srcAlive = true;
         for (int s = 0; i->srcExists(s); ++s)
            if (BanjoLiveness::gpr(i->getSrc(s)) && !aliveAfter(i->getSrc(s), ui->bb, pos[ui]))
               srcAlive = false;
         if (!srcAlive)
            continue;
         Instruction *c = cloneForward(fn, i);
         ui->bb->insertBefore(ui, c);
         pos[c] = pos[ui];
         groupHead = ui;
         groupValue = c->getDef(0);
         u->set(groupValue);
         ++cloned;
      }
   }
   return true;
}

// renut-ultimate (2026-12-18, the user's report: "This only happens for shaders that use more than 56 registers"): after
// register allocation, a fragment shader's colour outputs intact. Each output is a "mov $rN" (MOV_FINAL, from EXPORT) that
// the hardware reads at EXIT; nothing reads $rN after it as far as the allocator sees, so a register write placed after
// one may be given $rN and overwrite the colour. The rescue compile's passes (GlobalSink put an alpha computation at the
// top of the last block, PressureHoist the colour moves above it) made that: a red or black pixel where the colour was.
// Counted here, whatever pass placed it: the number of register writes after a MOV_FINAL, in its block, that overlap its
// register. nv50_ir_generate_code fails such a compile when the pressure passes are on (flag 2048) and the check is not
// turned off (flags2 4): DekoCompiler then keeps (or makes) the compile without them. UAM_FINAL_CHECK set: each one on
// stderr (the PC tool).
int
banjoFinalOutputsClobbered(Program *prog)
{
   extern const char *operationStr[];
   static const bool dump = uam_test_env("UAM_FINAL_CHECK") != nullptr;
   int bad = 0;
   if (!prog || prog->getType() != Program::TYPE_FRAGMENT)
      return 0;
   for (ArrayList::Iterator fi = prog->allFuncs.iterator(); !fi.end(); fi.next()) {
      Function *fn = reinterpret_cast<Function *>(fi.get());
      for (ArrayList::Iterator bi = fn->allBBlocks.iterator(); !bi.end(); bi.next()) {
         BasicBlock *bb = BasicBlock::get(bi);
         struct Final { int lo, hi; const Instruction *mov; };
         std::vector<Final> finals;
         for (Instruction *i = bb->getFirst(); i; i = i->next) {
            for (int d = 0; i->defExists(d) && !finals.empty(); ++d) {
               const Value *v = i->def(d).rep();
               if (!v || v->reg.file != FILE_GPR || v->reg.data.id < 0)
                  continue;
               const int lo = v->reg.data.id, hi = lo + std::max(1, (int)(v->reg.size + 3) / 4);
               for (const Final &f : finals) {
                  if (lo < f.hi && f.lo < hi) {
                     ++bad;
                     if (dump)
                        fprintf(stderr, "UAM_FINAL_CHECK: $r%d written by %s (serial %d) after the colour output "
                                "mov $r%d (serial %d)\n", lo, operationStr[i->op], i->serial, f.lo, f.mov->serial);
                  }
               }
            }
            if (i->op == OP_MOV && i->subOp == NV50_IR_SUBOP_MOV_FINAL && i->defExists(0)) {
               const Value *v = i->def(0).rep();
               if (v && v->reg.file == FILE_GPR && v->reg.data.id >= 0)
                  finals.push_back({v->reg.data.id, v->reg.data.id + std::max(1, (int)(v->reg.size + 3) / 4), i});
            }
         }
      }
   }
   return bad;
}

// fnxf_xiii (2026-10-22, tooling): UAM_VERIFY set: every register source defined before it is read (in its block,
// or in a block that dominates it; a phi's source by the end of the block it comes from). The PC tool's check of the
// passes that move and copy instructions.
static unsigned
banjoVerifySSA(Function *fn)
{
   unsigned bad = 0;
   std::unordered_map<const Instruction *, int> pos;
   for (IteratorRef it = fn->cfg.iteratorCFG(); !it->end(); it->next()) {
      BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get()));
      int k = 0;
      for (Instruction *i = bb->getFirst(); i; i = i->next)
         pos[i] = k++;
   }
   for (IteratorRef it = fn->cfg.iteratorCFG(); !it->end(); it->next()) {
      BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get()));
      for (Instruction *i = bb->getFirst(); i; i = i->next) {
         for (int s = 0; i->srcExists(s); ++s) {
            Value *v = i->getSrc(s);
            if (!BanjoLiveness::gpr(v) || v->defs.size() != 1)
               continue;
            Instruction *d = v->getUniqueInsn();
            if (!d || !d->bb)
               continue;
            BasicBlock *at = bb;
            int p = pos[i];
            if (i->op == OP_PHI) {
               int j = 0;
               at = nullptr;
               for (Graph::EdgeIterator ii = bb->cfg.incident(); !ii.end(); ii.next(), ++j)
                  if (j == s)
                     at = BasicBlock::get(ii.getNode());
               if (!at)
                  continue;
               p = 1 << 30;
            }
            const bool ok = d->bb == at ? pos[d] < p : at->dominatedBy(d->bb);
            if (!ok) {
               ++bad;
               fprintf(stderr, "VERIFY: %%%d used in BB:%d before its definition in BB:%d\n", v->id, at->getId(),
                       d->bb->getId());
            }
         }
      }
   }
   return bad;
}

static void
banjoPrintInsn(const Instruction *i)
{
   extern const char *operationStr[];
   std::string o = operationStr[i->op];
   char b[64];
   for (int d = 0; i->defExists(d); ++d) {
      snprintf(b, sizeof b, " %%%d", i->getDef(d)->id);
      o += b;
   }
   o += " <-";
   for (int s = 0; i->srcExists(s); ++s) {
      const Value *v = i->getSrc(s);
      switch (v->reg.file) {
      case FILE_IMMEDIATE: snprintf(b, sizeof b, " imm"); break;
      case FILE_MEMORY_CONST: snprintf(b, sizeof b, " c%d[0x%x]", v->reg.fileIndex, v->reg.data.offset); break;
      case FILE_SHADER_INPUT: snprintf(b, sizeof b, " in[0x%x]", v->reg.data.offset); break;
      case FILE_GPR: snprintf(b, sizeof b, " %%%d", v->id); break;
      case FILE_PREDICATE: snprintf(b, sizeof b, " p%%%d", v->id); break;
      default: snprintf(b, sizeof b, " f%d", int(v->reg.file)); break;
      }
      o += b;
   }
   fprintf(stderr, "%s\n", o.c_str());
}

static void
banjoPressureDump(Function *fn)
{
   BanjoLiveness L;
   L.build(fn);
   if (!L.ok)  // pgr3-nx: over the tables' budget
      return;
   unsigned best = 0;
   size_t bestB = 0;
   Instruction *bestI = nullptr;
   std::vector<uint8_t> bestSet;
   for (size_t b = 0; b < L.blocks.size(); ++b) {
      BasicBlock *bb = L.blocks[b];
      std::vector<uint8_t> live = L.liveOut[b];
      for (Instruction *i = bb->getExit(); i && i->op != OP_PHI; i = i->prev) {
         std::vector<uint8_t> at = live;
         for (int d = 0; i->defExists(d); ++d)
            if (BanjoLiveness::gpr(i->getDef(d)))
               at[i->getDef(d)->id] = 1;
         unsigned p = 0;
         for (size_t k = 0; k < L.n; ++k)
            if (at[k])
               p += BanjoLiveness::words(reinterpret_cast<Value *>(fn->allLValues.get(k)));
         if (p > best) {
            best = p; bestB = b; bestI = i; bestSet = at;
         }
         for (int d = 0; i->defExists(d); ++d)
            if (BanjoLiveness::gpr(i->getDef(d)))
               live[i->getDef(d)->id] = 0;
         for (int s = 0; i->srcExists(s); ++s)
            if (BanjoLiveness::gpr(i->getSrc(s)))
               live[i->getSrc(s)->id] = 1;
      }
   }
   fprintf(stderr, "PRESSURE %u words at BB:%d (of %zu blocks) before:\n", best, L.blocks[bestB]->getId(),
           L.blocks.size());
   if (bestI)
      banjoPrintInsn(bestI);
   for (size_t k = 0; k < L.n; ++k) {
      if (!bestSet[k])
         continue;
      Value *v = reinterpret_cast<Value *>(fn->allLValues.get(k));
      Instruction *d = v->getUniqueInsn();
      int gprSrcs = 0;
      if (d)
         for (int s = 0; d->srcExists(s); ++s)
            gprSrcs += BanjoLiveness::gpr(d->getSrc(s));
      fprintf(stderr, "  %%%d w%u def BB:%d uses %zu gprsrcs %d : ", v->id, BanjoLiveness::words(v),
              d && d->bb ? d->bb->getId() : -1, v->uses.size(), gprSrcs);
      if (d)
         banjoPrintInsn(d);
      else
         fprintf(stderr, "\n");
   }
}

#define RUN_PASS(l, n, f)                       \
   if (level >= (l)) {                          \
      if (dbgFlags & NV50_IR_DEBUG_VERBOSE)     \
         INFO("PEEPHOLE: %s\n", #n);            \
      n pass;                                   \
      if (!pass.f(this))                        \
         return false;                          \
      BANJO_LDG_AFTER(n)                        \
   }

// Port 539, pgr3-nx (2026-12-03): select arms. The translator's predicated Xenos
// instructions are selects on one condition in a row (`a1 = c ? f(a0) : a0; a2 = c ? g(a1) : a1`, the world shader's
// specular: a dozen selects a pixel). A select S on (c, cc) whose operand is another select on the same (c, cc) takes
// that select's operand of the same side; and a value read only where (c, cc) holds (its every use is the true operand
// of such a select, or an instruction itself read only there), or only where it does not, takes the matching operand of
// any select on (c, cc) it reads. Each pixel's written values are the same: a value changes only in pixels that never
// read it. Only arithmetic (no texture, derivative, interpolation, memory or flow instruction: a fetch's coordinates in
// one pixel decide its neighbours' level of detail), no predicated instruction, no operand with a modifier on the select's
// side. On by default; banjo flag 33554432 turns it off. Exact (tools/shader_equiv.py, every console variant).
namespace {
bool selArmOp(operation op)
{
   switch (op) {
   case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_MIN: case OP_MAX: case OP_ABS:
   case OP_NEG: case OP_SAT: case OP_NOT: case OP_AND: case OP_OR: case OP_XOR: case OP_SHL: case OP_SHR:
   case OP_RCP: case OP_RSQ: case OP_LG2: case OP_EX2: case OP_PREEX2: case OP_PRESIN: case OP_SIN: case OP_COS:
   case OP_SQRT: case OP_FLOOR: case OP_CEIL: case OP_TRUNC: case OP_CVT: case OP_SET: case OP_SLCT: case OP_MOV:
   case OP_EXTBF: case OP_INSBF: case OP_PERMT: case OP_POPCNT:
      return true;
   default:
      return false;
   }
}

bool selArmKeyed(const Instruction *i)
{
   return i && i->op == OP_SLCT && i->asCmp() && i->predSrc < 0 && i->srcExists(2) && !i->src(2).mod;
}

bool selArmSameKey(const Instruction *a, const Instruction *b)
{
   return selArmKeyed(a) && selArmKeyed(b) && a->getSrc(2) == b->getSrc(2) &&
          a->asCmp()->setCond == b->asCmp()->setCond && a->sType == b->sType && a->dType == b->dType;
}

int selArmSrcIndex(const Instruction *j, const ValueRef *ref)
{
   for (int s = 0; j->srcExists(s); ++s)
      if (&j->src(s) == ref)
         return s;
   return -1;
}
}  // namespace

class SelectArms : public Pass
{
private:
   virtual bool visit(Function *);
public:
   unsigned folded = 0;
};

// Port 539, pgr3-nx (2026-12-03): a select whose condition is a constant (an immediate, or a register a mov of one gave: the
// output trim's and the bound fetches' conditions that folded only after the selects were made) is a mov of the side it
// picks: dst = (src2 cc 0) ? src0 : src1, as nv50_ir_from_tgsi.cpp's CMP / UCMP make it. Exact. Banjo flag 67108864 off.
static bool constSelectValue(Value *v, uint32_t &out)
{
   if (!v)
      return false;
   if (v->reg.file == FILE_IMMEDIATE) {
      out = v->reg.data.u32;
      return true;
   }
   Instruction *d = v->getUniqueInsn();
   if (d && d->op == OP_MOV && d->predSrc < 0 && d->srcExists(0) && !d->srcExists(1) && !d->src(0).mod &&
       d->getSrc(0)->reg.file == FILE_IMMEDIATE && typeSizeof(d->dType) == 4) {
      out = d->getSrc(0)->reg.data.u32;
      return true;
   }
   return false;
}

static int constSelectCompare(CondCode cc, DataType ty, uint32_t bits)
{
   bool lt, eq, gt, unord = false;
   if (ty == TYPE_F32) {
      float f;
      memcpy(&f, &bits, 4);
      if (f != f) {
         unord = true;
         lt = eq = gt = false;
      } else {
         lt = f < 0.0f;
         eq = f == 0.0f;
         gt = f > 0.0f;
      }
   } else if (ty == TYPE_S32) {
      const int32_t s = int32_t(bits);
      lt = s < 0;
      eq = s == 0;
      gt = s > 0;
   } else if (ty == TYPE_U32) {
      lt = false;
      eq = bits == 0;
      gt = bits != 0;
   } else {
      return -1;
   }
   switch (cc) {
   case CC_LT: return lt;
   case CC_LE: return lt || eq;
   case CC_GT: return gt;
   case CC_GE: return gt || eq;
   case CC_EQ: return eq;
   case CC_NE: return !unord && !eq;
   case CC_LTU: return lt || unord;
   case CC_LEU: return lt || eq || unord;
   case CC_GTU: return gt || unord;
   case CC_GEU: return gt || eq || unord;
   case CC_EQU: return eq || unord;
   case CC_NEU: return !eq;
   default: return -1;
   }
}

static unsigned constSelects(Function *fn)
{
   unsigned folded = 0;
   for (ArrayList::Iterator bi = fn->allBBlocks.iterator(); !bi.end(); bi.next()) {
      BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(bi.get()));
      for (Instruction *i = bb->getEntry(); i; i = i->next) {
         if (i->op != OP_SLCT || !i->asCmp() || i->predSrc >= 0 || !i->srcExists(2) || i->src(2).mod)
            continue;
         uint32_t c;
         if (!constSelectValue(i->getSrc(2), c))
            continue;
         const int taken = constSelectCompare(i->asCmp()->setCond, i->sType, c);
         if (taken < 0)
            continue;
         const int side = taken ? 0 : 1;
         if (i->src(side).mod)
            continue;
         static const bool dbg = uam_test_env("UAM_CONSTSEL_DEBUG") != NULL;  // the PC tool
         if (dbg) {
            fprintf(stderr, "CONSTSEL side %d: d %d/%d s %d c=%08x src0 file %d src1 file %d def file %d size %d bb %d\n",
                    side, int(i->dType), int(i->defExists(1)), int(i->sType), c, int(i->getSrc(0)->reg.file),
                    int(i->getSrc(1)->reg.file), int(i->getDef(0)->reg.file), int(i->getDef(0)->reg.size),
                    i->bb ? i->bb->getId() : -1);
            fflush(stderr);
         }
         // Its readers take the picked value (an immediate through a mov of its own: not every operand slot takes one);
         // the select, read by nothing now, goes in the next DeadCodeElim. (Not turned into a mov in place: a
         // CmpInstruction released as a plain one corrupted the instruction pools.)
         Value *v = i->getSrc(side);
         if (!i->defExists(0) || i->defExists(1) || i->getDef(0)->reg.file != FILE_GPR)
            continue;
         if (v->reg.file == FILE_GPR) {
            i->def(0).replace(i->src(side), false);
         } else {
            BuildUtil bld(fn->getProgram());
            bld.setPosition(i, false);
            LValue *t = bld.getSSA(typeSizeof(i->dType));
            bld.mkMov(t, v, i->dType);
            i->def(0).replace(ValueRef(t), false);
         }
         ++folded;
      }
   }
   return folded;
}

// Port 539, pgr3-nx (2026-12-03): the alpha test's discard (a predicated OP_DISCARD) moved up to just after its predicate is
// made, in its block, so a pixel it kills skips the arithmetic between (the 3D shaders compute the alpha early and test
// it after the colour). Only when nothing it would cross, and nothing after it to the program's end, is a texture,
// derivative, interpolation, memory, export or flow instruction: a killed pixel's later values feed only its own
// discarded output (a quad's neighbours read none of them), so every written pixel is the same. Banjo flag 134217728
// turns it off.
static unsigned earlyDiscards(Function *fn)
{
   unsigned moved = 0;
   std::vector<BasicBlock *> bbs;
   for (ArrayList::Iterator bi = fn->allBBlocks.iterator(); !bi.end(); bi.next())
      bbs.push_back(BasicBlock::get(reinterpret_cast<Graph::Node *>(bi.get())));
   auto unsafe = [](const Instruction *i) {
      if (i->asTex() || i->asFlow())
         return true;
      switch (i->op) {
      case OP_QUADOP: case OP_QUADON: case OP_QUADPOP: case OP_DFDX: case OP_DFDY: case OP_LINTERP: case OP_PINTERP:
      case OP_LOAD: case OP_STORE: case OP_EXPORT: case OP_VFETCH: case OP_PFETCH: case OP_EMIT: case OP_RESTART:
      case OP_ATOM: case OP_SUSTB: case OP_SUSTP: case OP_SULDB: case OP_SULDP: case OP_SUREDB: case OP_SUREDP:
      case OP_RDSV: case OP_WRSV: case OP_SHFL: case OP_VOTE: case OP_BAR: case OP_MEMBAR: case OP_DISCARD:
         return true;
      default:
         return false;
      }
   };
   // Nothing after (in any block after this one in the function's order) may read a neighbour or have an effect.
   for (size_t b = 0; b < bbs.size(); ++b) {
      for (Instruction *i = bbs[b]->getEntry(); i; i = i->next) {
         if (i->op != OP_DISCARD || i->predSrc < 0)
            continue;
         Value *p = i->getPredicate();
         Instruction *def = p ? p->getUniqueInsn() : NULL;
         if (!def || def->bb != i->bb)
            continue;
         bool ok = true;
         for (Instruction *j = i->next; j && ok; j = j->next)
            if (unsafe(j) && j->op != OP_DISCARD)
               ok = false;
         // the blocks reachable from this one (its successors, theirs, ...)
         std::vector<BasicBlock *> work;
         std::unordered_set<BasicBlock *> seen;
         for (Graph::EdgeIterator ei = i->bb->cfg.outgoing(); !ei.end(); ei.next())
            work.push_back(BasicBlock::get(ei.getNode()));
         while (!work.empty() && ok) {
            BasicBlock *nb = work.back();
            work.pop_back();
            if (!nb || nb == i->bb || !seen.insert(nb).second)
               continue;
            for (Instruction *j = nb->getEntry(); j && ok; j = j->next)
               if (unsafe(j) && j->op != OP_DISCARD && j->op != OP_BRA && j->op != OP_JOIN && j->op != OP_JOINAT &&
                   j->op != OP_EXIT)
                  ok = false;
            for (Graph::EdgeIterator ei = nb->cfg.outgoing(); !ei.end(); ei.next())
               work.push_back(BasicBlock::get(ei.getNode()));
         }
         if (!ok)
            continue;
         Instruction *after = def;  // the discard goes right after the predicate's definition
         bool cross_ok = true;
         unsigned crossed = 0;
         for (Instruction *j = def->next; j && j != i; j = j->next, ++crossed)
            if (unsafe(j) || j->op == OP_PHI)
               cross_ok = false;
         if (!cross_ok || crossed == 0)
            continue;
         Instruction *next_i = i->next;
         i->bb->remove(i);
         after->bb->insertAfter(after, i);
         ++moved;
         i = next_i ? next_i->prev : NULL;
         if (!i)
            break;
      }
   }
   return moved;
}

bool
SelectArms::visit(Function *fn)
{
   if (!(banjoFlags & 134217728))
      folded += earlyDiscards(fn);
   if (!(banjoFlags & 67108864))
      folded += constSelects(fn);
   std::vector<Instruction *> all;
   for (ArrayList::Iterator bi = fn->allBBlocks.iterator(); !bi.end(); bi.next()) {
      BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(bi.get()));
      // Not in a function with a loop: the checks (tools/nvir_equiv.py) run none, so none is changed.
      for (Graph::EdgeIterator ei = bb->cfg.outgoing(); !ei.end(); ei.next())
         if (ei.getType() == Graph::Edge::BACK)
            return true;
      for (Instruction *i = bb->getEntry(); i; i = i->next)
         all.push_back(i);
   }
   // guard[I]: (the select whose key I is read under, the side: 0 true, 1 false)
   std::unordered_map<Instruction *, std::pair<Instruction *, int> > guard;
   bool changed = true;
   for (int round = 0; changed && round < 64; ++round) {
      changed = false;
      for (Instruction *i : all) {
         if (guard.count(i) || !selArmOp(i->op) || i->predSrc >= 0 || i->fixed || !i->defExists(0) ||
             i->defExists(1) || i->getDef(0)->reg.file != FILE_GPR || i->getDef(0)->uses.empty())
            continue;
         Instruction *key = NULL;
         int side = -1;
         bool ok = true;
         for (ValueRef *ref : i->getDef(0)->uses) {
            Instruction *j = ref->getInsn();
            Instruction *k = NULL;
            int sd = -1;
            if (!j) {
               ok = false;
            } else if (selArmKeyed(j)) {
               const int s = selArmSrcIndex(j, ref);
               if (s == 0 || s == 1) {
                  k = j;
                  sd = s;
               } else {
                  ok = false;
               }
            } else {
               auto g = guard.find(j);
               if (g != guard.end()) {
                  k = g->second.first;
                  sd = g->second.second;
               } else {
                  ok = false;
               }
            }
            if (!ok)
               break;
            if (!key) {
               key = k;
               side = sd;
            } else if (!selArmSameKey(key, k) || side != sd) {
               ok = false;
               break;
            }
         }
         if (ok && key) {
            guard[i] = std::make_pair(key, side);
            changed = true;
         }
      }
   }
   for (Instruction *i : all) {
      if (!selArmOp(i->op) || i->predSrc >= 0)
         continue;
      auto g = guard.find(i);
      for (int s = 0; i->srcExists(s); ++s) {
         Instruction *key = NULL;
         int side = -1;
         if (selArmKeyed(i) && (s == 0 || s == 1)) {  // a select's own sides: its key
            key = i;
            side = s;
         } else if (g != guard.end()) {  // anything else read only on one side of a key
            key = g->second.first;
            side = g->second.second;
         }
         if (!key)
            continue;
         Value *v = i->getSrc(s);
         Instruction *d = v ? v->getUniqueInsn() : NULL;
         if (!d || d == i || !selArmSameKey(key, d) || d->src(side).mod)
            continue;
         Value *arm = d->getSrc(side);
         if (!arm || arm == v)
            continue;
         i->setSrc(s, arm);
         ++folded;
      }
   }
   return true;
}

// uam patches 21 to 26 (port 1204, from fh1-nx, KazekiKitten, 2026-12-26; its console runs tested them one at a time): the
// same bits with fewer or cheaper instructions, after the last select pass. Each has a bit of the second flags word that
// turns it off: 16 patch 21, 32 patch 22, 64 patch 23, 128 patch 24, 256 patch 25, 512 patch 26.
class ExactForms : public Pass
{
public:
   explicit ExactForms(unsigned off, bool early = false) : off(off), early(early) {}

private:
   const unsigned off;  // g_banjo_flags2
   const bool early;    // only neverTrue (before SelectArms, which folds selects with a constant mask)

   virtual bool visit(BasicBlock *);
   bool selectTest(Instruction *);
   bool sharedNegative(Instruction *);
   void clampTop(Instruction *);
   void query(Instruction *);
   void neverTrue(Instruction *);
   void alignedMask(Instruction *);

   BuildUtil bld;
};

static bool
isConstant(Instruction *i, ImmediateValue &k)
{
   return i && i->op == OP_MOV && !i->getPredicate() && !i->fixed && i->defCount() == 1 && typeSizeof(i->dType) == 4 &&
          i->def(0).getFile() == FILE_GPR && i->src(0).getFile() == FILE_IMMEDIATE && i->src(0).getImmediate(k);
}

// Both sides of an equality shifted right by the same count: their unshifted words (the caller masks the low bits).
static uint32_t
sameShift(Value *&a, Value *&b)
{
   Instruction *x = a->getUniqueInsn(), *y = b->getUniqueInsn();
   ImmediateValue m, n;
   if (!x || !y || x->op != OP_SHR || y->op != OP_SHR || x->dType != TYPE_U32 || y->dType != TYPE_U32 ||
       x->subOp || y->subOp || x->getPredicate() || y->getPredicate() || x->src(0).mod || y->src(0).mod ||
       x->src(0).getFile() != FILE_GPR || y->src(0).getFile() != FILE_GPR || !x->src(1).getImmediate(m) ||
       !y->src(1).getImmediate(n) || m.reg.data.u32 != n.reg.data.u32 || !m.reg.data.u32 || m.reg.data.u32 > 31)
      return 0;
   for (Instruction *shr : { x, y })
      for (ValueRef *ref : shr->getDef(0)->uses)
         if (!ref->getInsn() || ref->getInsn()->op != OP_SET)
            return 0;  // the shift stays
   a = x->getSrc(0);
   b = y->getSrc(0);
   return m.reg.data.u32;
}

// Patch 21. ICMP compares its third source with zero itself: an integer SET that only makes masks for selects is not needed
// for a compare with zero, and an equality of two registers is a XOR (full rate, SET is half rate). fh1-nx wrote the same
// for float compares (FCMP) and left it off: whether FCMP passes integer arms (the bits of a denormal) through unchanged was
// never seen on the console. It is not here.
bool
ExactForms::selectTest(Instruction *set)
{
   if (set->getPredicate() || set->defCount() != 1 || set->srcCount() != 2 || set->subOp || set->fixed ||
       set->flagsDef >= 0 || set->flagsSrc >= 0 || set->def(0).getFile() != FILE_GPR || set->getDef(0)->uses.empty())
      return false;
   // (an operand read through an address register would lose it in the XOR below)
   if (isFloatType(set->sType) || typeSizeof(set->sType) != 4 || set->src(0).getFile() != FILE_GPR || set->src(0).mod ||
       set->src(1).mod || set->src(1).isIndirect(0))
      return false;
   const CondCode cc = set->asCmp()->setCond;
   if (cc != CC_EQ && cc != CC_NE)
      return false;
   for (ValueRef *ref : set->getDef(0)->uses) {
      Instruction *u = ref->getInsn();
      if (!u || u->op != OP_SLCT || u->getSrc(2) != set->getDef(0) || u->src(2).mod || u->getSrc(0) == u->getSrc(2) ||
          u->getSrc(1) == u->getSrc(2) || isFloatType(u->sType) || isFloatType(u->dType) || typeSizeof(u->dType) != 4 ||
          (u->asCmp()->setCond != CC_NE && u->asCmp()->setCond != CC_EQ))
         return false;
   }

   ImmediateValue zero;
   Value *test;
   if (set->src(1).getImmediate(zero) && !zero.reg.data.u32) {
      test = set->getSrc(0);
   } else {
      Value *a = set->getSrc(0), *b = set->getSrc(1);
      const uint32_t shift = set->src(1).getFile() == FILE_GPR ? sameShift(a, b) : 0;
      bld.setPosition(set, false);
      test = bld.mkOp2v(OP_XOR, TYPE_U32, bld.getSSA(), a, b);
      if (shift)
         test = bld.mkOp2v(OP_AND, TYPE_U32, bld.getSSA(), test, bld.mkImm(~0u << shift));
   }
   while (!set->getDef(0)->uses.empty()) {
      CmpInstruction *u = (*set->getDef(0)->uses.begin())->getInsn()->asCmp();
      const bool inverse = u->setCond == CC_EQ;  // (the first side is for a mask of 0)
      u->setSrc(2, test);
      u->setCond = inverse ? inverseCondCode(cc) : cc;
   }
   return true;
}

// Patch 22. A constant whose negative an earlier instruction of the block already loads (+-FLT_MAX around a division, +-0.5,
// +-1) is that register with the NEG modifier: the same bits.
bool
ExactForms::sharedNegative(Instruction *mov)
{
   ImmediateValue k, n;
   if (!isConstant(mov, k) || !(k.reg.data.u32 & 0x7f800000) || (k.reg.data.u32 & 0x7fffffff) > 0x7f800000)
      return false;  // (no zero, denormal or NaN)
   Value *const v = mov->getDef(0);
   if (v->uses.empty())
      return false;
   Instruction *other = NULL;
   for (Instruction *i = mov->prev; i && !other; i = i->prev)
      if (isConstant(i, n) && n.reg.data.u32 == (k.reg.data.u32 ^ 0x80000000))
         other = i;
   if (!other)
      return false;
   const Modifier neg(NV50_IR_MOD_NEG);
   for (ValueRef *ref : v->uses) {
      Instruction *u = ref->getInsn();
      if (!u || u->bb != mov->bb || u->sType != TYPE_F32)
         return false;
      switch (u->op) {
      case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_MIN: case OP_MAX: case OP_SET:
         break;
      default:
         return false;
      }
      for (int s = 0; u->srcExists(s); ++s)
         if (u->getSrc(s) == v && (u->src(s).isIndirect(0) || u->src(s).mod.abs() ||
                                   !prog->getTarget()->isModSupported(u, s, neg)))
            return false;
   }
   while (!v->uses.empty()) {
      ValueRef *ref = *v->uses.begin();
      ref->mod = ref->mod ^ neg;
      ref->set(other->getDef(0));
   }
   return true;
}

// Patch 23. sat(x * min(max(r, k), FLT_MAX)), x no denormal, 0 * anything = 0: any other x times FLT_MAX is past 1 on either
// side (the smallest normal gives 4), as it is times infinity, and the max leaves no NaN. So the min does nothing there.
void
ExactForms::clampTop(Instruction *min)
{
   ImmediateValue k;
   if (min->dType != TYPE_F32 || min->getPredicate() || min->src(0).mod || min->src(1).mod)
      return;
   const int s = isConstant(min->getSrc(1)->getUniqueInsn(), k) && k.reg.data.u32 == 0x7f7fffff ? 0 :
                 isConstant(min->getSrc(0)->getUniqueInsn(), k) && k.reg.data.u32 == 0x7f7fffff ? 1 : -1;
   Instruction *max = s < 0 ? NULL : min->getSrc(s)->getUniqueInsn();
   if (!max || max->op != OP_MAX || max->dType != TYPE_F32 || max->getPredicate() || max->defCount() != 1)
      return;
   bool number = false;
   for (int m = 0; m < 2; ++m)
      number |= max->src(m).getFile() == FILE_GPR && isConstant(max->getSrc(m)->getUniqueInsn(), k) &&
                (k.reg.data.u32 & 0x7fffffff) <= 0x7f800000;
   if (!number)
      return;
   for (ValueRef *ref : min->getDef(0)->uses) {
      Instruction *u = ref->getInsn();
      if (!u || u->op != OP_MUL || u->dType != TYPE_F32 || !u->saturate || !u->dnz || u->postFactor)
         return;
      Instruction *x = u->getSrc(u->getSrc(0) == min->getDef(0) ? 1 : 0)->getUniqueInsn();
      if (!x || x->dType != TYPE_F32 || prog->getType() == Program::TYPE_COMPUTE ||
          (x->op != OP_ADD && x->op != OP_SUB && x->op != OP_MIN && x->op != OP_MAX))
         return;  // (NVC0LegalizeSSA::handleFTZ makes these flush denormals)
   }
   min->def(0).replace(min->getSrc(s), false);
}

// Patch 24. A texture's size as a float and back is the size (at most 16 bits; not a buffer's, which can pass a float's 24).
// The TXQ's level 0 stays in a register: from RZ fh1-nx's console returned wrong sizes (a black world; every check on the
// PC had passed). tools/uam_hazards.py rejects a TXQ from RZ.
void
ExactForms::query(Instruction *i)
{
   Instruction *f = i->getSrc(0)->getUniqueInsn();
   if (i->dType != TYPE_S32 && i->dType != TYPE_U32)
      return;
   if (i->sType != TYPE_F32 || i->src(0).mod || i->getPredicate() || i->saturate || i->subOp || !f || f->op != OP_CVT ||
       f->dType != TYPE_F32 || (f->sType != TYPE_U32 && f->sType != TYPE_S32) || f->subOp || f->src(0).mod ||
       f->saturate || f->getPredicate() || f->src(0).getFile() != FILE_GPR)
      return;
   Instruction *q = f->getSrc(0)->getUniqueInsn();
   if (q && q->op == OP_TXQ && q->asTex()->tex.query == TXQ_DIMS && q->asTex()->tex.target != TEX_TARGET_BUFFER)
      i->def(0).replace(f->getSrc(0), false);
}

// Patch 25. 0 < -|x| is false for every x, NaN too.
void
ExactForms::neverTrue(Instruction *set)
{
   ImmediateValue zero;
   if (set->getPredicate() || set->defCount() != 1 || set->srcCount() != 2 || set->subOp || set->fixed ||
       set->flagsDef >= 0 || set->flagsSrc >= 0 || set->def(0).getFile() != FILE_GPR || set->sType != TYPE_F32 ||
       set->asCmp()->setCond != CC_LT || !set->src(0).getImmediate(zero) || zero.reg.data.u32 << 1 ||
       set->src(1).mod != Modifier(NV50_IR_MOD_NEG | NV50_IR_MOD_ABS))
      return;
   bld.setPosition(set, false);
   Value *const no = bld.loadImm(NULL, uint32_t(0));
   for (Value *v = set->getDef(0); !v->uses.empty();) {
      ValueRef *ref = *v->uses.begin();
      Instruction *u = ref->getInsn();
      if (u->op == OP_MOV && !ref->mod)
         u->setSrc(0, bld.mkImm(uint32_t(0)));
      else
         ref->set(no);
   }
}

// Patch 26. A mask of the low bits that are 0 already: (a << 2) + (b & ~3) needs no & ~3 (a fetch's address).
void
ExactForms::alignedMask(Instruction *i)
{
   ImmediateValue mask, shift, low;
   if (typeSizeof(i->dType) != 4 || i->getPredicate() || i->src(0).mod || i->src(1).mod ||
       i->src(0).getFile() != FILE_GPR || !i->src(1).getImmediate(mask) || !mask.reg.data.u32)
      return;
   const uint32_t cleared = ~mask.reg.data.u32;
   Instruction *sum = i->getSrc(0)->getUniqueInsn();
   if ((cleared & (cleared + 1)) || !sum || sum->op != OP_SHLADD || sum->getPredicate() || sum->defCount() != 1 ||
       typeSizeof(sum->dType) != 4 ||
       sum->src(0).mod || sum->src(2).mod || !sum->src(1).getImmediate(shift) || shift.reg.data.u32 > 31 ||
       (cleared >> shift.reg.data.u32))
      return;
   Instruction *base = sum->src(2).getFile() == FILE_GPR ? sum->getSrc(2)->getUniqueInsn() : NULL;
   if (!base || base->op != OP_AND || base->getPredicate() || base->src(0).mod || base->src(1).mod ||
       (!base->src(1).getImmediate(low) && !base->src(0).getImmediate(low)) || (low.reg.data.u32 & cleared))
      return;  // (the constant is the first source where the other one is a constant buffer's word)
   i->def(0).replace(i->getSrc(0), false);
}

bool
ExactForms::visit(BasicBlock *bb)
{
   if (early) {  // (run only without bit 256)
      for (Instruction *i = bb->getEntry(); i; i = i->next)
         if (i->op == OP_SET)
            neverTrue(i);
      return true;
   }
   for (Instruction *i = bb->getEntry(), *next; i; i = next) {
      next = i->next;
      if (i->op == OP_SET) {
         if (!(off & 16u) && selectTest(i))
            delete_Instruction(prog, i);
      } else if (i->op == OP_MIN) {
         if (!(off & 64u))
            clampTop(i);
      } else if (i->op == OP_CVT) {
         if (!(off & 128u))
            query(i);
      } else if (i->op == OP_AND) {
         if (!(off & 512u))
            alignedMask(i);
      }
   }
   if (off & 32u)
      return true;
   for (Instruction *i = bb->getEntry(), *next; i; i = next) {
      next = i->next;
      if (sharedNegative(i))
         delete_Instruction(prog, i);
   }
   return true;
}

#include "codegen/nv50_ir_peephole_lights.inl"  // ports 2009 to 2011

bool
Program::optimizeSSA(int level)
{
   // Ports 2009 to 2011: a translated game shader's passes (nv50_ir_peephole_lights.inl), each with its bit of the second word
   const bool pixel = getType() == Program::TYPE_FRAGMENT;
   const bool lights = level >= 2 && (pixel || getType() == Program::TYPE_VERTEX) && getTarget()->getChipset() >= NVISA_GM107_CHIPSET;
   RUN_PASS(1, DeadCodeElim, buryAll);
   RUN_PASS(1, CopyPropagation, run);
   RUN_PASS(1, MergeSplits, run);
   RUN_PASS(2, GlobalCSE, run);
   RUN_PASS(1, LocalCSE, run);
   RUN_PASS(2, AlgebraicOpt, run);
   RUN_PASS(2, ModifierFolding, run); // before load propagation -> less checks
   if (lights && !(g_banjo_flags2 & 65536u))
      RUN_PASS(2, RangeFold, run);  // uam patch 38
   RUN_PASS(1, ConstantFolding, foldAll);
   RUN_PASS(0, Split64BitOpPreRA, run);
   RUN_PASS(2, LateAlgebraicOpt, run);
   if (banjoFlags & 4)
      RUN_PASS(2, ShlAddDistribute, run);  // banjo-nx (2026-10-18)
   RUN_PASS(1, LoadPropagation, run);
   RUN_PASS(1, IndirectPropagation, run);
   if (banjoFlags & 2) {
      RUN_PASS(2, GlobalOffsetFold, run);  // banjo-nx (2026-10-18)
      RUN_PASS(2, LocalCSE, run);
   }
   RUN_PASS(2, MemoryOpt, run);
   RUN_PASS(2, LocalCSE, run);
   if (banjoFlags & 32)
      RUN_PASS(2, DomCSE, run);  // banjo-nx (2026-10-18)
   if (banjoFlags & 256)
      RUN_PASS(2, UniformJoins, run);  // banjo-nx (2026-10-18)
   if (banjoFlags & 512)
      RUN_PASS(2, TexCluster, run);  // banjo-nx (2026-10-19)
   if (banjoFlags & 2048) {  // port 163 (from fnxf_xiii, 2026-10-21): the pressure passes
      PressureSink sink;
      sink.textures = (banjoFlags & 4096) != 0;
      sink.allowNeutral = (banjoFlags & 8192) != 0;
      sink.passTextures = (banjoFlags & 131072) != 0;
      if (level >= 2 && (banjoFlags & 65536)) {
         GlobalSink gs;
         gs.rules = &sink;
         for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
            gs.run(reinterpret_cast<Function *>(fi.get()));
      }
      if (level >= 2 && !sink.run(this, false, true))
         return false;
      if (banjoFlags & 16384) {
         PressureHoist hoist;
         hoist.rules = &sink;
         hoist.allowNeutral = (banjoFlags & 32768) != 0;
         if (level >= 2 && !hoist.run(this, false, true))
            return false;
      }
   }
   // banjo-nx (2026-10-18): after MemoryOpt, which makes the two loads of a word the shifts read one.
   if (getTarget()->getChipset() >= NVISA_GM107_CHIPSET && (banjoFlags & 1)) {
      RUN_PASS(2, PermuteOpt, run);
      RUN_PASS(2, LocalCSE, run);  // the selector selects of one fetch's words, and their immediates
   }
   if (getTarget()->getChipset() >= NVISA_GM107_CHIPSET && !(banjoFlags & 2147483648u)) {  // pgr3-nx (uam patch 16)
      RUN_PASS(2, ConversionFold, run);
      RUN_PASS(2, LocalCSE, run);
   }
   if (level >= 2 && (banjoFlags & 262144)) {  // port 163 (fnxf_xiii, 2026-10-22): after the last LocalCSE
      Remat remat;
      remat.alu = (banjoFlags & 524288) != 0;
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         remat.run(reinterpret_cast<Function *>(fi.get()));
      static const bool dump = uam_test_env("UAM_PRESSURE_DUMP") != nullptr;  // once (the PC tool)
      if (dump)
         fprintf(stderr, "REMAT %u\n", remat.cloned);
   }
   if (level >= 2 && getTarget()->getChipset() >= NVISA_GM107_CHIPSET && !(g_banjo_flags2 & 256u)) {  // uam patch 25 (port 1204)
      ExactForms never(g_banjo_flags2, true);
      if (!never.run(this, false, true))
         return false;
   }
   if (level >= 2 && !(banjoFlags & 33554432)) {  // Port 539, pgr3-nx (2026-12-03): select arms (on unless the flag is set)
      SelectArms arms;
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         arms.run(reinterpret_cast<Function *>(fi.get()));
      static const bool stats = uam_test_env("UAM_SELARMS_STATS") != nullptr;  // the PC tool
      if (stats)
         fprintf(stderr, "SELARMS %u\n", arms.folded);
   }
   if (level >= 2 && getTarget()->getChipset() >= NVISA_GM107_CHIPSET && (g_banjo_flags2 & 752u) != 752u) {  // uam patches 21-24, 26 (port 1204)
      ExactForms forms(g_banjo_flags2);
      if (!forms.run(this, false, true))
         return false;
   }
   if (level >= 2 && getTarget()->getChipset() >= NVISA_GM107_CHIPSET && !(banjoFlags & 2147483648u)) {  // pgr3-nx (patch 16)
      ConversionFold fold;
      fold.masks = true;
      if (!fold.run(this, false, true))
         return false;
   }
   static const bool light_stats = uam_test_env("UAM_LIGHT_STATS") != nullptr;  // the PC tool
   if (lights && !(g_banjo_flags2 & 131072u)) {  // uam patch 39
      unsigned folded = 0;
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         folded += samePhis(reinterpret_cast<Function *>(fi.get()));
      if (folded && !(banjoFlags & 262144)) {  // (Remat's copies would be one value again)
         RUN_PASS(2, CopyPropagation, run);
         RUN_PASS(2, GlobalCSE, run);
         RUN_PASS(2, LocalCSE, run);
      }
      if (light_stats)
         fprintf(stderr, "SAMEPHIS %u\n", folded);
   }
   if (lights && !(g_banjo_flags2 & 524288u)) {  // uam patch 40
      MaskToWeight weights;
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         weights.run(reinterpret_cast<Function *>(fi.get()));
      if (light_stats)
         fprintf(stderr, "MASKWEIGHT %u\n", weights.removed);
   }
   RUN_PASS(0, DeadCodeElim, buryAll);
   if (lights && (g_banjo_flags2 & 4194304u)) {  // uam patch 43, only when asked for
      ZeroSkip skip;
      skip.fetches = pixel && (g_banjo_flags2 & 8388608u);
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         skip.run(reinterpret_cast<Function *>(fi.get()));
      TestFirst first;
      if (skip.fetches)
         for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
            first.run(reinterpret_cast<Function *>(fi.get()));
      if (light_stats)
         fprintf(stderr, "ZEROSKIP %u regions %u TESTFIRST %u fetches %u\n", skip.regions, skip.moved, first.moved, first.fetches);
   }
   if (lights && pixel && (g_banjo_flags2 & 2097152u)) {  // uam patch 42, only when asked for
      KillFirst kill;
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         kill.run(reinterpret_cast<Function *>(fi.get()));
      if (light_stats)
         fprintf(stderr, "KILLFIRST %u\n", kill.moved);
   }
   static const bool verify = uam_test_env("UAM_VERIFY") != nullptr;  // port 163 (fnxf_xiii): the PC tool's checks
   if (verify)
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         banjoVerifySSA(reinterpret_cast<Function *>(fi.get()));
   static const bool pdump = uam_test_env("UAM_PRESSURE_DUMP") != nullptr;
   if (pdump)
      for (ArrayList::Iterator fi = allFuncs.iterator(); !fi.end(); fi.next())
         banjoPressureDump(reinterpret_cast<Function *>(fi.get()));

   return true;
}

bool
Program::optimizePostRA(int level)
{
   RUN_PASS(2, FlatteningPass, run);
   RUN_PASS(2, PostRaLoadPropagation, run);
   // Port 567 (fnv-nx, CypherNoodle/FNV-NX at e9e53ce; banjo flag 268435456, OFF by default): on Maxwell the pass is
   // skipped. Its pairs are for dual issue, which this uam's GM107 emitter never does (wwhd patch 7, kDualIssue false),
   // and its search still stalled on Fallout: New Vegas's largest pixel shaders. Not exact: the pass also moves an
   // independent instruction between two others, so the code's order (not its result) changes, and that order may
   // have hidden some latency; a port with compile stalls tries it on the console.
   if (!(banjoFlags & 268435456u) || getTarget()->getChipset() < NVISA_GM107_CHIPSET)
      RUN_PASS(2, PostRADualIssue, run);
   // pgr3-nx (2026-12-15, uam patch 18): unless banjo flag 16777216 is set. UAM_SCHED: the PC tool's test of it, 12 numbers
   // (the latencies, the units' clocks) and the mode; 0: not at all.
   const char *sp = uam_test_env("UAM_SCHED");
   if (!(banjoFlags & 16777216u) && getTarget()->getChipset() >= NVISA_GM107_CHIPSET && (!sp || strcmp(sp, "0"))) {
      if (!sp)
         sp = "";
      PostRASchedule sched;
      int v[13] = {}, got = 0;
      for (const char *c = sp; got < 13 && *c; ++got) {
         char *end;
         v[got] = int(strtol(c, &end, 10));
         c = *end ? end + 1 : end;
      }
      if (got == 13)
         sched.mode = v[12];
      for (int k = 0; got >= 12 && k < 12; ++k)
         (k < 6 ? sched.latency[k] : sched.busy[k - 6]) = v[k];
      if (level >= 2 && !sched.run(this, false, true))
         return false;
   }

   return true;
}

}
