/*
 * Copyright 2011 Christoph Bumiller
 *           2014 Red Hat Inc.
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
#include "codegen/nv50_ir_build_util.h"

#include "codegen/nv50_ir_target_nvc0.h"
#include "codegen/nv50_ir_lowering_gm107.h"

#include <algorithm>
#include <limits>

extern "C" unsigned nv50_ir_get_banjo_flags2();  // renut-ultimate patch 19's off switch (nv50_ir_peephole.cpp)

namespace nv50_ir {

#define QOP_ADD  0
#define QOP_SUBR 1
#define QOP_SUB  2
#define QOP_MOV2 3

//             UL UR LL LR
#define QUADOP(q, r, s, t)                      \
   ((QOP_##q << 6) | (QOP_##r << 4) |           \
    (QOP_##s << 2) | (QOP_##t << 0))

#define SHFL_BOUND_QUAD 0x1c03

void
GM107LegalizeSSA::handlePFETCH(Instruction *i)
{
   Value *src0;

   if (i->src(0).getFile() == FILE_GPR && !i->srcExists(1))
      return;

   bld.setPosition(i, false);
   src0 = bld.getSSA();

   if (i->srcExists(1))
      bld.mkOp2(OP_ADD , TYPE_U32, src0, i->getSrc(0), i->getSrc(1));
   else
      bld.mkOp1(OP_MOV , TYPE_U32, src0, i->getSrc(0));

   i->setSrc(0, src0);
   i->setSrc(1, NULL);
}

void
GM107LegalizeSSA::handleLOAD(Instruction *i)
{
   if (i->src(0).getFile() != FILE_MEMORY_CONST)
      return;
   if (i->src(0).isIndirect(0))
      return;
   if (typeSizeof(i->dType) != 4)
      return;

   i->op = OP_MOV;
}

// pgr4-nx patch 1 (packed half precision): dk_h2op's PACK, two f32 into a pair of halves. The packs that take a bound
// 2D gather's components 0 and 1 (and 2 and 3), when they are all its results' uses, make the gather a TLD4S.F16
// (tex.f16): it writes those pairs itself, no conversion. The others become HMUL2 (a * (1, 0)) and HFMA2
// (b * (0, 1) + that); finite values (an infinity times 0 is a NaN in the other lane).
// renut-ultimate patch 19 (2026-12-18, for MAKO's packed-half taps): a bound 2D sample
// (TEXS: textureLod / texture) and a bound 2D texel load (TLDS: texelFetch) the same way: TEXS.F16 and TLDS.F16 write
// components 0 1 into their first register and 2 3 into their second, as halves (Ryujinx's TexsF16 / TldsF16: opcodes
// 1101000 and 1101001, bit 59 clear; InstEmitTexture.cs EmitTexs). Off with UAM_BANJO_FLAGS2 bit 2 (nv50_ir_get_banjo_flags2).
static int
h2TexComponent(const TexInstruction *tex, const Value *v)
{
   for (int c = 0, k = 0; c < 4; ++c) {
      if (!(tex->tex.mask & (1 << c)))
         continue;
      if (tex->getDef(k) == v)
         return c;
      ++k;
   }
   return -1;
}

static bool
h2GatherCanF16(const TexInstruction *tex)
{
   if (tex->tex.f16 || tex->tex.rIndirectSrc >= 0 || tex->tex.sIndirectSrc >= 0 || tex->tex.derivAll ||
       tex->tex.target.isShadow() || (tex->tex.target != TEX_TARGET_2D && tex->tex.target != TEX_TARGET_RECT))
      return false;
   switch (tex->op) {
   case OP_TXG:
      return tex->tex.useOffsets <= 1;
   // patch 19: the short forms' 2D variants (RegAlloc's isScalarTexGM107: TEXS.2D, .LZ and .LL without offsets; TLDS.2D
   // .LZ / .LL, with or without AOFFI); the target and its sources as the f32 form's
   case OP_TEX:
   case OP_TXL:
      return !tex->tex.useOffsets && !(nv50_ir_get_banjo_flags2() & 2u);
   case OP_TXF:
      return tex->tex.useOffsets <= 1 && !(nv50_ir_get_banjo_flags2() & 2u);
   default:
      return false;
   }
}

void
GM107LegalizeSSA::handleH2Packs(Function *fn)
{
   std::vector<Instruction *> packs;
   for (IteratorRef it = fn->cfg.iteratorCFG(); !it->end(); it->next()) {
      BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get()));
      for (Instruction *i = bb->getEntry(); i; i = i->next)
         if (i->op == OP_H2 && (i->subOp & NV50_IR_SUBOP_H2_PACK))
            packs.push_back(i);
   }
   if (packs.empty())
      return;

   // The gathers, in the order of their first pack (no pointer order: the same code every time).
   std::vector<TexInstruction *> texs;
   for (Instruction *p : packs) {
      Instruction *d = p->getSrc(0)->getInsn();
      TexInstruction *tex = d ? d->asTex() : NULL;
      if (tex && h2GatherCanF16(tex) && std::find(texs.begin(), texs.end(), tex) == texs.end())
         texs.push_back(tex);
   }
   for (TexInstruction *tex : texs) {
      Instruction *pair[2] = { NULL, NULL };
      bool ok = true;
      for (Instruction *p : packs) {
         if (!p || p->getSrc(0)->getInsn() != tex)
            continue;
         const int cx = h2TexComponent(tex, p->getSrc(0));
         const int cy = h2TexComponent(tex, p->getSrc(1));
         if (cx < 0 || (cx & 1) || cy != cx + 1 || pair[cx >> 1]) {
            ok = false;
            break;
         }
         pair[cx >> 1] = p;
      }
      for (int d = 0; ok && tex->defExists(d); ++d) {
         for (Value::UseIterator u = tex->getDef(d)->uses.begin(); u != tex->getDef(d)->uses.end(); ++u) {
            const Instruction *ui = (*u)->getInsn();
            if (ui != pair[0] && ui != pair[1])
               ok = false;
         }
      }
      if (!ok || (!pair[0] && !pair[1]))
         continue;
      Value *def[2];
      for (int k = 0; k < 2; ++k) {
         def[k] = NULL;
         if (pair[k]) {
            def[k] = pair[k]->getDef(0);
            pair[k]->setDef(0, NULL);
            *std::find(packs.begin(), packs.end(), pair[k]) = NULL;
            delete_Instruction(prog, pair[k]);
         }
      }
      if (!def[0])
         def[0] = bld.getSSA();  // TLD4S (and TEXS / TLDS, patch 19) writes its first pair anyway
      for (int d = 3; d >= 0; --d)
         if (tex->defExists(d))
            tex->setDef(d, NULL);
      tex->setDef(0, def[0]);
      if (def[1])
         tex->setDef(1, def[1]);
      tex->tex.mask = def[1] ? 0xf : 0x3;
      tex->tex.f16 = true;
   }

   for (Instruction *p : packs) {
      if (!p)
         continue;
      bld.setPosition(p, false);
      Instruction *lo = bld.mkOp2(OP_H2, TYPE_U32, bld.getSSA(), p->getSrc(0), bld.loadImm(NULL, 0x00003c00u));
      lo->subOp = 1 | (1 << 2);  // HMUL2, a an f32 broadcast: (a, 0)
      p->subOp = 2 | (1 << 2);   // HFMA2, a an f32 broadcast, b and c pairs: (b * 0 + a, b * 1 + 0)
      p->setSrc(0, p->getSrc(1));
      p->setSrc(1, bld.loadImm(NULL, 0x3c000000u));
      p->setSrc(2, lo->getDef(0));
   }
}

bool
GM107LegalizeSSA::visit(Function *fn)
{
   bld.setProgram(fn->getProgram());
   handleH2Packs(fn);
   return true;
}

bool
GM107LegalizeSSA::visit(Instruction *i)
{
   switch (i->op) {
   case OP_PFETCH:
      handlePFETCH(i);
      break;
   case OP_LOAD:
      handleLOAD(i);
      break;
   default:
      break;
   }
   return true;
}

bool
GM107LoweringPass::handleManualTXD(TexInstruction *i)
{
   // See NVC0LoweringPass::handleManualTXD for rationale. This function
   // implements the same logic, but using SM50-friendly primitives.
   static const uint8_t qOps[2] =
      { QUADOP(MOV2, ADD,  MOV2, ADD),  QUADOP(MOV2, MOV2, ADD,  ADD) };
   Value *def[4][4];
   Value *crd[3], *arr, *shadow;
   Value *tmp;
   Instruction *tex, *add;
   Value *quad = bld.mkImm(SHFL_BOUND_QUAD);
   int l, c;
   const int dim = i->tex.target.getDim() + i->tex.target.isCube();
   const int array = i->tex.target.isArray();
   const int indirect = i->tex.rIndirectSrc >= 0;

   i->op = OP_TEX; // no need to clone dPdx/dPdy later

   for (c = 0; c < dim; ++c)
      crd[c] = bld.getScratch();
   arr = bld.getScratch();
   shadow = bld.getScratch();
   tmp = bld.getScratch();

   for (l = 0; l < 4; ++l) {
      Value *src[3], *val;
      Value *lane = bld.mkImm(l);
      bld.mkOp(OP_QUADON, TYPE_NONE, NULL);
      // Make sure lane 0 has the appropriate array/depth compare values
      if (l != 0) {
         if (array)
            bld.mkOp3(OP_SHFL, TYPE_F32, arr, i->getSrc(0), lane, quad);
         if (i->tex.target.isShadow())
            bld.mkOp3(OP_SHFL, TYPE_F32, shadow, i->getSrc(array + dim + indirect), lane, quad);
      }

      // mov coordinates from lane l to all lanes
      for (c = 0; c < dim; ++c) {
         bld.mkOp3(OP_SHFL, TYPE_F32, crd[c], i->getSrc(c + array), lane, quad);
      }

      // add dPdx from lane l to lanes dx
      for (c = 0; c < dim; ++c) {
         bld.mkOp3(OP_SHFL, TYPE_F32, tmp, i->dPdx[c].get(), lane, quad);
         add = bld.mkOp2(OP_QUADOP, TYPE_F32, crd[c], tmp, crd[c]);
         add->subOp = qOps[0];
         add->lanes = 1; /* abused for .ndv */
      }

      // add dPdy from lane l to lanes dy
      for (c = 0; c < dim; ++c) {
         bld.mkOp3(OP_SHFL, TYPE_F32, tmp, i->dPdy[c].get(), lane, quad);
         add = bld.mkOp2(OP_QUADOP, TYPE_F32, crd[c], tmp, crd[c]);
         add->subOp = qOps[1];
         add->lanes = 1; /* abused for .ndv */
      }

      // normalize cube coordinates if necessary
      if (i->tex.target.isCube()) {
         for (c = 0; c < 3; ++c)
            src[c] = bld.mkOp1v(OP_ABS, TYPE_F32, bld.getSSA(), crd[c]);
         val = bld.getScratch();
         bld.mkOp2(OP_MAX, TYPE_F32, val, src[0], src[1]);
         bld.mkOp2(OP_MAX, TYPE_F32, val, src[2], val);
         bld.mkOp1(OP_RCP, TYPE_F32, val, val);
         for (c = 0; c < 3; ++c)
            src[c] = bld.mkOp2v(OP_MUL, TYPE_F32, bld.getSSA(), crd[c], val);
      } else {
         for (c = 0; c < dim; ++c)
            src[c] = crd[c];
      }

      // texture
      bld.insert(tex = cloneForward(func, i));
      if (l != 0) {
         if (array)
            tex->setSrc(0, arr);
         if (i->tex.target.isShadow())
            tex->setSrc(array + dim + indirect, shadow);
      }
      for (c = 0; c < dim; ++c)
         tex->setSrc(c + array, src[c]);
      // broadcast results from lane 0 to all lanes
      if (l != 0)
         for (c = 0; i->defExists(c); ++c)
            bld.mkOp3(OP_SHFL, TYPE_F32, tex->getDef(c), tex->getDef(c), bld.mkImm(0), quad);
      bld.mkOp(OP_QUADPOP, TYPE_NONE, NULL);

      // save results
      for (c = 0; i->defExists(c); ++c) {
         Instruction *mov;
         def[c][l] = bld.getSSA();
         mov = bld.mkMov(def[c][l], tex->getDef(c));
         mov->fixed = 1;
         mov->lanes = 1 << l;
      }
   }

   for (c = 0; i->defExists(c); ++c) {
      Instruction *u = bld.mkOp(OP_UNION, TYPE_U32, i->getDef(c));
      for (l = 0; l < 4; ++l)
         u->setSrc(l, def[c][l]);
   }

   i->bb->remove(i);
   return true;
}

bool
GM107LoweringPass::handleDFDX(Instruction *insn)
{
   Instruction *shfl;
   int qop = 0, xid = 0;

   switch (insn->op) {
   case OP_DFDX:
      qop = QUADOP(SUB, SUBR, SUB, SUBR);
      xid = 1;
      break;
   case OP_DFDY:
      qop = QUADOP(SUB, SUB, SUBR, SUBR);
      xid = 2;
      break;
   default:
      assert(!"invalid dfdx opcode");
      break;
   }

   shfl = bld.mkOp3(OP_SHFL, TYPE_F32, bld.getScratch(), insn->getSrc(0),
                    bld.mkImm(xid), bld.mkImm(SHFL_BOUND_QUAD));
   shfl->subOp = NV50_IR_SUBOP_SHFL_BFLY;
   insn->op = OP_QUADOP;
   insn->subOp = qop;
   insn->lanes = 0; /* abused for !.ndv */
   insn->setSrc(1, insn->getSrc(0));
   insn->setSrc(0, shfl->getDef(0));
   return true;
}

bool
GM107LoweringPass::handlePFETCH(Instruction *i)
{
   Value *tmp0 = bld.getScratch();
   Value *tmp1 = bld.getScratch();
   Value *tmp2 = bld.getScratch();
   bld.mkOp1(OP_RDSV, TYPE_U32, tmp0, bld.mkSysVal(SV_INVOCATION_INFO, 0));
   bld.mkOp2(OP_SHR , TYPE_U32, tmp1, tmp0, bld.mkImm(16));
   bld.mkOp2(OP_AND , TYPE_U32, tmp0, tmp0, bld.mkImm(0xff));
   bld.mkOp2(OP_AND , TYPE_U32, tmp1, tmp1, bld.mkImm(0xff));
   if (i->getSrc(1))
      bld.mkOp2(OP_ADD , TYPE_U32, tmp2, i->getSrc(0), i->getSrc(1));
   else
      bld.mkOp1(OP_MOV , TYPE_U32, tmp2, i->getSrc(0));
   bld.mkOp3(OP_MAD , TYPE_U32, tmp0, tmp0, tmp1, tmp2);
   i->setSrc(0, tmp0);
   i->setSrc(1, NULL);
   return true;
}

bool
GM107LoweringPass::handlePOPCNT(Instruction *i)
{
   Value *tmp = bld.mkOp2v(OP_AND, i->sType, bld.getScratch(),
                           i->getSrc(0), i->getSrc(1));
   i->setSrc(0, tmp);
   i->setSrc(1, NULL);
   return true;
}

bool
GM107LoweringPass::handleSUQ(TexInstruction *suq)
{
   Value *ind = suq->getIndirectR();
   //Value *handle; // fincs-edit
   const int slot = suq->tex.r;
   const int mask = suq->tex.mask;

   /* fincs-edit: Added support for proper non-bindless access
   if (suq->tex.bindless)
      handle = ind;
   else
      handle = loadTexHandle(ind, slot + 32);
   */
   bool bindless = suq->tex.bindless;
   if (!bindless && ind) {
      bindless = true;
      ind = loadTexHandle(ind, slot + 32);
   }

   suq->tex.r = bindless ? 0xff : (prog->driver->io.texBindBase/4 + slot + 32); // fincs-edit
   suq->tex.s = 0x1f;

   suq->setIndirectR(NULL);
   suq->setSrc(0, bindless ? ind : bld.loadImm(NULL, 0)); // fincs-edit
   suq->tex.rIndirectSrc = bindless ? 0 : -1; // fincs-edit
   suq->setSrc(1, bld.loadImm(NULL, 0));
   suq->tex.query = TXQ_DIMS;
   suq->op = OP_TXQ;

   // We store CUBE / CUBE_ARRAY as a 2D ARRAY. Make sure that depth gets
   // divided by 6.
   if (mask & 0x4 && suq->tex.target.isCube()) {
      int d = util_bitcount(mask & 0x3);
      bld.setPosition(suq, true);
      bld.mkOp2(OP_DIV, TYPE_U32, suq->getDef(d), suq->getDef(d),
                bld.loadImm(NULL, 6));
   }

   // Samples come from a different query. If we want both samples and dims,
   // create a second suq.
   if (mask & 0x8) {
      int d = util_bitcount(mask & 0x7);
      Value *dst = suq->getDef(d);
      TexInstruction *samples = suq;
      assert(dst);

      if (mask != 0x8) {
         suq->setDef(d, NULL);
         suq->tex.mask &= 0x7;
         samples = cloneShallow(func, suq);
         for (int i = 0; i < d; i++)
            samples->setDef(d, NULL);
         samples->setDef(0, dst);
         suq->bb->insertAfter(suq, samples);
      }
      samples->tex.mask = 0x4;
      samples->tex.query = TXQ_TYPE;
   }

   if (suq->tex.target.isMS()) {
      bld.setPosition(suq, true);

      if (mask & 0x1)
         bld.mkOp2(OP_SHR, TYPE_U32, suq->getDef(0), suq->getDef(0),
                   loadMsAdjInfo32(suq->tex.target, 0, slot, ind, bindless));
      if (mask & 0x2) {
         int d = util_bitcount(mask & 0x1);
         bld.mkOp2(OP_SHR, TYPE_U32, suq->getDef(d), suq->getDef(d),
                   loadMsAdjInfo32(suq->tex.target, 1, slot, ind, bindless));
      }
   }

   return true;
}

//
// - add quadop dance for texturing
// - put FP outputs in GPRs
// - convert instruction sequences
//
bool
GM107LoweringPass::visit(Instruction *i)
{
   bld.setPosition(i, false);

   if (i->cc != CC_ALWAYS)
      checkPredicate(i);

   switch (i->op) {
   case OP_PFETCH:
      return handlePFETCH(i);
   case OP_DFDX:
   case OP_DFDY:
      return handleDFDX(i);
   case OP_POPCNT:
      return handlePOPCNT(i);
   case OP_SUQ:
      return handleSUQ(i->asTex());
   default:
      return NVC0LoweringPass::visit(i);
   }
}

} // namespace nv50_ir
