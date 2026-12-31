/*
 * renut-ultimate, port 2009 to 2011 (2026-12-28): the passes that splatterhouse-nx (youlaX, 2026-12-26; its uam patches 22 to 31,
 * the first of them scconv-nx's) made for translated Xbox 360 shaders, on top of nv50_ir_peephole.cpp, which includes this file
 * inside namespace nv50_ir. The same licence as that file's. docs: ../../PATCHES.md, patches 38 to 43.
 */

// Port 2009, uam patch 38 (scconv-nx and splatterhouse-nx, 2026-12-26): values known to lie in a range. The guards that a
// translated Xbox 360 shader puts round reciprocals, roots and comparisons, where they can do nothing. Each the same bits for
// every input, a NaN or an infinity too. Pixel and vertex shaders of a game: c3[0x53c] and c3[0x5ec] are SharedConstants'
// FLT_MAX and -FLT_MAX there (render/draw.cpp flt_max, kNegFltMax; g_UboShared.v[83].w and v[94].w).
// 1. min(x, FLT_MAX) where x is never above 1: max(log2(saturate(..)), -FLT_MAX), a saturate, a select of such values.
// 2. c ? a : (c & k): the select's other arm is 0 where c is 0.
// 3. |x * (c ? 1 : -1)|: |x| (Renut's VPOS sign, of which most shaders take the absolute value).
// 4. max(x, a) and min(x, a) where x is a number that is never past a (Renut's two clamps of a reciprocal to +-FLT_MAX, after
//    max(x, 1)). 5. x < -x is x < 0. 6. the product of two comparisons' 1.0 / 0.0 is one comparison and the other.
// (Their -|x| > 0 is patch 25 here; their max(rsq(|x|), -FLT_MAX), not the same for a NaN, is left out.) Off: flags2 bit 65536.
class RangeFold : public Pass
{
public:
   unsigned folded = 0;
private:
   virtual bool visit(BasicBlock *);
   static bool isShared(const Value *v, unsigned offset);
   static bool atMostOne(const Value *v, int depth);
   static bool immIs(const ValueRef &ref, uint32_t bits);
   static bool signSelect(const Instruction *i);

   // What a 32-bit float value can be. Every number it takes is in [lo, hi]
   // (the bounds hold also for a value that may be a NaN: they are about its other results); num: it is never a NaN.
   struct Range { double lo, hi; bool num; };
   static Range rangeOf(const ValueRef &ref, int depth);
   static Range rangeOf(const Value *v, int depth);
   static Range wider(double lo, double hi, bool num, double rel);
   static bool flushed(const Value *v);
   static bool isSet(const Instruction *i);
   bool dropBound(Instruction *i);
   bool ownNegative(Instruction *i);
   bool setProduct(Instruction *i);
};

bool
RangeFold::isShared(const Value *v, unsigned offset)
{
   const Instruction *ld = v ? const_cast<Value *>(v)->getUniqueInsn() : NULL;
   if (!ld || ld->op != OP_LOAD || typeSizeof(ld->dType) != 4 || ld->src(0).getFile() != FILE_MEMORY_CONST ||
       ld->src(0).isIndirect(0) || ld->src(0).isIndirect(1))
      return false;
   const Symbol *sym = ld->getSrc(0)->asSym();
   return sym && sym->reg.fileIndex == 3 && unsigned(sym->reg.data.offset) == offset;
}

bool
RangeFold::immIs(const ValueRef &ref, uint32_t bits)
{
   ImmediateValue imm;
   return !ref.mod && ref.getImmediate(imm) && imm.reg.data.u32 == bits;
}

// v (read without a modifier) is a number <= 1, never a NaN
bool
RangeFold::atMostOne(const Value *v, int depth)
{
   const Instruction *i = v ? const_cast<Value *>(v)->getUniqueInsn() : NULL;
   if (!i || depth > 6 || typeSizeof(i->dType) != 4)
      return false;
   if (i->saturate && i->dType == TYPE_F32)
      return true;
   switch (i->op) {
   case OP_SAT:
      return i->dType == TYPE_F32;
   case OP_LG2:  // of a number in [-inf, 1]: a negative one gives a NaN, so only of a saturate
   {
      const Instruction *a = i->src(0).mod ? NULL : i->getSrc(0)->getUniqueInsn();
      return a && a->dType == TYPE_F32 && (a->saturate || a->op == OP_SAT);
   }
   case OP_MAX:
      if (i->dType != TYPE_F32)
         return false;
      for (int s = 0; s < 2; ++s)
         if (!i->src(s).mod && !i->src(1 - s).mod && isShared(i->getSrc(s), 0x5ec) &&
             atMostOne(i->getSrc(1 - s), depth + 1))
            return true;
      return false;
   default:
      return false;
   }
}

// c ? 1.0 : -1.0 or the other way round
bool
RangeFold::signSelect(const Instruction *i)
{
   return i && i->op == OP_SLCT && typeSizeof(i->dType) == 4 &&
      ((immIs(i->src(0), 0x3f800000) && immIs(i->src(1), 0xbf800000)) ||
       (immIs(i->src(0), 0xbf800000) && immIs(i->src(1), 0x3f800000)));
}

RangeFold::Range
RangeFold::wider(double lo, double hi, bool num, double rel)
{
   // the GPU's rounding and its approximations, generously, then what a float cannot hold
   const double inf = std::numeric_limits<double>::infinity(), top = 3.4028234663852886e38;
   Range r = { lo - std::fabs(lo) * rel - 1e-37, hi + std::fabs(hi) * rel + 1e-37, num };
   if (std::isnan(r.lo) || r.lo < -top)
      r.lo = -inf;
   if (std::isnan(r.hi) || r.hi > top)
      r.hi = inf;
   return r;
}

RangeFold::Range
RangeFold::rangeOf(const ValueRef &ref, int depth)
{
   const double inf = std::numeric_limits<double>::infinity();
   const Range any = { -inf, inf, false };
   if (!ref.get() || ref.isIndirect(0))
      return any;
   Range r = any;
   ImmediateValue imm;
   if (ref.getFile() == FILE_IMMEDIATE) {
      const float f = ref.get()->reg.data.f32;
      if (std::isnan(f))
         return any;
      r.lo = r.hi = f;
      r.num = true;
   } else {
      r = rangeOf(ref.get(), depth);
   }
   if (ref.mod.abs()) {
      const double a = std::fabs(r.lo), c = std::fabs(r.hi);
      r.lo = r.lo > 0 ? r.lo : r.hi < 0 ? c : 0.0;
      r.hi = std::max(a, c);
   }
   if (ref.mod.neg()) {
      const double t = r.lo;
      r.lo = -r.hi;
      r.hi = -t;
   }
   if (ref.mod & Modifier(NV50_IR_MOD_NOT) || ref.mod & Modifier(NV50_IR_MOD_SAT))
      return any;
   return r;
}

RangeFold::Range
RangeFold::rangeOf(const Value *v, int depth)
{
   const double inf = std::numeric_limits<double>::infinity();
   const Range any = { -inf, inf, false };
   if (!v || depth > 8 || v->reg.file != FILE_GPR || v->reg.size != 4)
      return any;
   const Instruction *i = const_cast<Value *>(v)->getUniqueInsn();
   if (!i || i->getPredicate() || typeSizeof(i->dType) != 4)
      return any;
   if (isShared(v, 0x53c)) {
      const Range r = { 3.4028234663852886e38, 3.4028234663852886e38, true };
      return r;
   }
   if (isShared(v, 0x5ec)) {
      const Range r = { -3.4028234663852886e38, -3.4028234663852886e38, true };
      return r;
   }
   if (i->op == OP_MOV && i->src(0).getFile() == FILE_IMMEDIATE)
      return i->src(0).mod ? any : rangeOf(i->src(0), depth + 1);
   if (i->dType != TYPE_F32 || i->postFactor)
      return any;
   if (i->saturate || i->op == OP_SAT) {
      const Range r = { 0.0, 1.0, true };  // of a NaN: 0
      return r;
   }
   switch (i->op) {
   case OP_SET: case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR:
   {
      const Range r = { 0.0, 1.0, true };
      return r;
   }
   default:
      break;
   }
   if (i->sType != TYPE_F32)
      return any;
   switch (i->op) {
   case OP_ABS: case OP_NEG:
   {
      Range r = rangeOf(i->src(0), depth + 1);
      if (i->op == OP_NEG) {
         const double t = r.lo;
         r.lo = -r.hi;
         r.hi = -t;
      } else {
         const double a = std::fabs(r.lo), c = std::fabs(r.hi);
         r.lo = r.lo > 0 ? r.lo : r.hi < 0 ? c : 0.0;
         r.hi = std::max(a, c);
      }
      return r;
   }
   case OP_MAX: case OP_MIN:
   {
      // A NaN operand gives the other one.
      const Range a = rangeOf(i->src(0), depth + 1), c = rangeOf(i->src(1), depth + 1);
      const bool mx = i->op == OP_MAX;
      Range r;
      r.num = a.num || c.num;
      r.lo = mx ? std::max(a.lo, c.lo) : std::min(a.lo, c.lo);
      r.hi = mx ? std::max(a.hi, c.hi) : std::min(a.hi, c.hi);
      if (!a.num) {
         r.lo = std::min(r.lo, c.lo);
         r.hi = std::max(r.hi, c.hi);
      }
      if (!c.num) {
         r.lo = std::min(r.lo, a.lo);
         r.hi = std::max(r.hi, a.hi);
      }
      return r;
   }
   case OP_RCP:
   {
      const Range a = rangeOf(i->src(0), depth + 1);
      if (!(a.lo > 1e-30))
         return any;
      return wider(1.0 / a.hi, 1.0 / a.lo, a.num, 1e-5);
   }
   case OP_MUL:
   {
      const Range a = rangeOf(i->src(0), depth + 1), c = rangeOf(i->src(1), depth + 1);
      if (std::isinf(a.lo) || std::isinf(a.hi) || std::isinf(c.lo) || std::isinf(c.hi))
         return any;
      const double p[4] = { a.lo * c.lo, a.lo * c.hi, a.hi * c.lo, a.hi * c.hi };
      return wider(*std::min_element(p, p + 4), *std::max_element(p, p + 4), a.num && c.num, 1e-6);
   }
   case OP_ADD: case OP_SUB:
   {
      const Range a = rangeOf(i->src(0), depth + 1);
      Range c = rangeOf(i->src(1), depth + 1);
      if (std::isinf(a.lo) || std::isinf(a.hi) || std::isinf(c.lo) || std::isinf(c.hi))
         return any;
      if (i->op == OP_SUB) {
         const double t = c.lo;
         c.lo = -c.hi;
         c.hi = -t;
      }
      return wider(a.lo + c.lo, a.hi + c.hi, a.num && c.num, 1e-6);
   }
   default:
      return any;
   }
}

// v holds no denormal: it comes from an instruction whose result is flushed (all of these are marked ftz before the code is
// made, unless they are dnz, which is not counted on), so that one flush fewer after it is not seen.
bool
RangeFold::flushed(const Value *v)
{
   const Instruction *i = const_cast<Value *>(v)->getUniqueInsn();
   if (!i || i->dType != TYPE_F32 || i->sType != TYPE_F32 || i->dnz || i->getPredicate())
      return false;
   switch (i->op) {
   case OP_ADD: case OP_SUB: case OP_MIN: case OP_MAX: case OP_SAT:
   case OP_SET: case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR:
      return true;
   default:
      return false;
   }
}

bool
RangeFold::dropBound(Instruction *i)
{
   const bool mx = i->op == OP_MAX;
   if ((i->op != OP_MAX && i->op != OP_MIN) || i->dType != TYPE_F32 || i->sType != TYPE_F32 || i->saturate)
      return false;
   for (int s = 0; s < 2; ++s) {
      Value *x = i->getSrc(1 - s);
      if (i->src(1 - s).mod || i->src(s).mod || x->reg.file != FILE_GPR)
         continue;
      const Range a = rangeOf(i->src(1 - s), 0), c = rangeOf(i->src(s), 0);
      // Past it by nothing: an equal bound is the same number (never two zeros: those have a sign).
      if (!a.num || !c.num || (mx ? !(a.lo >= c.hi) : !(a.hi <= c.lo)))
         continue;
      if ((mx ? c.hi : c.lo) == 0.0 || !flushed(x))
         continue;
      i->def(0).replace(x, false);
      return true;
   }
   return false;
}

bool
RangeFold::isSet(const Instruction *i)
{
   return i && (i->op == OP_SET || i->op == OP_SET_AND || i->op == OP_SET_OR || i->op == OP_SET_XOR);
}

bool
RangeFold::ownNegative(Instruction *i)
{
   if (!isSet(i) || i->sType != TYPE_F32)
      return false;
   for (int s = 0; s < 2; ++s) {
      if (i->src(1 - s).mod || i->src(s).getFile() != FILE_GPR)
         continue;
      if (i->src(s).mod == Modifier(NV50_IR_MOD_NEG)) {  // (as ModifierFolding leaves it; the peer's pass saw only a neg of its own)
         if (i->getSrc(s) != i->getSrc(1 - s))
            continue;
      } else {
         const Instruction *n = i->src(s).mod ? NULL : i->getSrc(s)->getUniqueInsn();
         if (!n || n->op != OP_NEG || n->dType != TYPE_F32 || n->sType != TYPE_F32 || n->saturate || n->getPredicate() ||
             n->src(0).mod || n->getSrc(0) != i->getSrc(1 - s))
            continue;
      }
      BuildUtil bld(prog);
      bld.setPosition(i, false);
      i->setSrc(s, bld.loadImm(NULL, 0.0f));
      i->src(s).mod = Modifier(0);
      return true;
   }
   return false;
}

bool
RangeFold::setProduct(Instruction *i)
{
   if (i->op != OP_MUL || i->dType != TYPE_F32 || i->sType != TYPE_F32 || i->saturate || i->postFactor ||
       i->src(0).mod || i->src(1).mod || i->src(0).getFile() != FILE_GPR || i->src(1).getFile() != FILE_GPR ||
       i->getSrc(0) == i->getSrc(1))
      return false;
   Instruction *a = i->getSrc(0)->getUniqueInsn(), *c = i->getSrc(1)->getUniqueInsn();
   if (!a || !c || a == c || a->bb != i->bb || c->bb != i->bb)
      return false;
   if (c->op != OP_SET)
      std::swap(a, c);
   if (c->op != OP_SET || !isSet(a) || a->dType != TYPE_F32 || c->dType != TYPE_F32 || a->fixed || c->fixed ||
       a->getPredicate() || c->getPredicate() || a->defExists(1) || c->defExists(1) || a->flagsSrc >= 0 ||
       c->flagsSrc >= 0 || a->getDef(0)->refCount() != 1 || c->getDef(0)->refCount() != 1 ||
       !prog->getTarget()->isOpSupported(OP_SET_AND, c->sType))
      return false;
   // (as AlgebraicOpt::handleLOGOP)
   Instruction *p = cloneForward(func, a), *q = cloneShallow(func, c);
   i->bb->insertAfter(i, q);
   i->bb->insertAfter(i, p);
   p->dType = TYPE_U8;
   p->getDef(0)->reg.file = FILE_PREDICATE;
   p->getDef(0)->reg.size = 1;
   q->setSrc(2, p->getDef(0));
   q->op = OP_SET_AND;
   q->setDef(0, i->getDef(0));
   delete_Instruction(prog, i);
   return true;
}

bool
RangeFold::visit(BasicBlock *bb)
{
   Instruction *next;
   for (Instruction *i = bb->getEntry(); i; i = next) {
      next = i->next;
      if (i->fixed || i->getPredicate() || !i->defExists(0) || i->defExists(1))
         continue;
      if (dropBound(i)) {
         ++folded;
         continue;
      }
      if (ownNegative(i))
         ++folded;
      if (setProduct(i)) {
         ++folded;
         continue;
      }
      if (i->op == OP_MIN && i->dType == TYPE_F32 && !i->saturate && !i->src(0).mod && !i->src(1).mod) {
         for (int s = 0; s < 2; ++s)
            if (isShared(i->getSrc(s), 0x53c) && atMostOne(i->getSrc(1 - s), 0)) {
               i->def(0).replace(i->getSrc(1 - s), false);
               ++folded;
               break;
            }
         continue;
      }
      if (i->op == OP_SLCT && typeSizeof(i->dType) == 4 && i->asCmp()->setCond == CC_NE && !isFloatType(i->sType) &&
          !i->src(1).mod && !i->src(2).mod) {
         const Instruction *a = i->getSrc(1)->getUniqueInsn();
         if (a && a->op == OP_AND && !a->src(0).mod && !a->src(1).mod && !a->getPredicate() && !a->srcExists(2) &&
             (a->getSrc(0) == i->getSrc(2) || a->getSrc(1) == i->getSrc(2))) {
            BuildUtil bld(prog);
            bld.setPosition(i, false);
            i->setSrc(1, bld.loadImm(NULL, 0u));
            ++folded;
         }
      }
      // |x * +-1|: this instruction's reads of it
      for (int s = 0; i->srcExists(s) && s < 3; ++s) {
         if (i->src(s).getFile() != FILE_GPR || i->sType != TYPE_F32)
            continue;
         if (!(i->src(s).mod.abs() || (i->op == OP_ABS && s == 0)))
            continue;
         const Instruction *m = i->getSrc(s)->getUniqueInsn();
         if (!m || m->op != OP_MUL || m->dType != TYPE_F32 || m->saturate || m->postFactor || m->getPredicate())
            continue;
         for (int t = 0; t < 2; ++t) {
            if (m->src(t).mod || !signSelect(m->getSrc(t)->getUniqueInsn()))
               continue;
            const bool neg = i->src(s).mod.neg();
            Value *x = m->getSrc(1 - t);
            if (x->reg.file != FILE_GPR)
               break;
            i->setSrc(s, x);
            i->src(s).mod = Modifier(neg ? NV50_IR_MOD_NEG_ABS : NV50_IR_MOD_ABS);
            if (i->op == OP_ABS && !neg)
               i->src(s).mod = Modifier(0);
            ++folded;
            break;
         }
      }
   }
   return true;
}

// Port 2009, uam patch 39 (splatterhouse-nx, 2026-12-26): a phi whose ways all bring the same value is that value. Left behind when the
// other passes make both sides of a translated shader's `if` alike; it hides the value from every pass after it. Off: flags2 bit 131072.
static unsigned samePhis(Function *fn)
{
   unsigned folded = 0;
   for (bool again = true; again;) {
      again = false;
      for (ArrayList::Iterator bi = fn->allBBlocks.iterator(); !bi.end(); bi.next()) {
         BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(bi.get()));
         for (Instruction *i = bb->getPhi(), *next; i && i->op == OP_PHI; i = next) {
            next = i->next;
            Value *v = NULL;
            bool same = i->defExists(0) && !i->defExists(1);
            for (int s = 0; same && i->srcExists(s); ++s) {
               Value *x = i->getSrc(s);
               if (i->src(s).mod)
                  same = false;
               else if (x == i->getDef(0))
                  continue;  // round a loop: itself
               else if (!v)
                  v = x;
               else
                  same = v == x;
            }
            if (!same || !v || !v->asLValue() || v->reg.file != i->getDef(0)->reg.file || v->reg.size != i->getDef(0)->reg.size)
               continue;
            i->def(0).replace(v, false);
            delete_Instruction(fn->getProgram(), i);
            ++folded;
            again = true;
         }
      }
   }
   return folded;
}

// Port 2009, uam patch 40 (splatterhouse-nx, 2026-12-26): a bone's row is read as (row & mask), four words, the mask all ones when the index
// is in range and zero when it is not, and each word is then multiplied by the bone's weight. Where zero wins a product (dnz),
// (v & m) * w is v * (w & m): one AND of the weight serves the row's four words. Only a zero's sign can differ, and only for an
// index out of range. Off: flags2 bit 524288. The words' own ANDs die when every use of them was such a product.
class MaskToWeight
{
public:
   unsigned removed = 0;
   void run(Function *);
};

void
MaskToWeight::run(Function *fn)
{
   struct Use { Instruction *user; int s; Value *word; };
   // (the groups in the order they are met, not by address: the code must not depend on where the allocator puts a block)
   struct Group { BasicBlock *bb; Value *weight; std::vector<Use> uses; };
   struct Mask { std::vector<Instruction *> ands; std::vector<Group> by; };
   std::vector<Value *> order;
   std::unordered_map<Value *, Mask> masks;
   for (IteratorRef it = fn->cfg.iteratorDFS(true); !it->end(); it->next()) {
      BasicBlock *bb = BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get()));
      for (Instruction *i = bb->getEntry(); i; i = i->next) {
         if (i->op != OP_AND || typeSizeof(i->dType) != 4 || i->getPredicate() || i->flagsDef >= 0 || i->defExists(1) || i->fixed ||
             i->getDef(0)->reg.file != FILE_GPR || i->src(0).mod || i->src(1).mod || i->src(0).getFile() != FILE_GPR ||
             i->src(1).getFile() != FILE_GPR)
            continue;
         int k = -1;
         for (int s = 0; s < 2; ++s) {
            const Instruction *d = i->getSrc(s)->getInsn();
            if (d && d->op == OP_SET && (d->dType == TYPE_U32 || d->dType == TYPE_S32) && !d->getPredicate())
               k = s;
         }
         if (k < 0)
            continue;
         Value *m = i->getSrc(k), *v = i->getSrc(1 - k);
         std::vector<Use> us;
         bool ok = !i->getDef(0)->uses.empty();
         for (Value::UseIterator u = i->getDef(0)->uses.begin(); ok && u != i->getDef(0)->uses.end(); ++u) {
            Instruction *x = (*u)->getInsn();
            ok = (x->op == OP_MUL || x->op == OP_MAD) && x->dnz && x->dType == TYPE_F32 && x->sType == TYPE_F32;
            int s = -1;
            for (int q = 0; ok && x->srcExists(q); ++q)
               if (x->getSrc(q) == i->getDef(0)) {
                  ok = s < 0 && q < 2;
                  s = q;
               }
            ok = ok && s >= 0 && x->src(1 - s).getFile() == FILE_GPR && !x->src(1 - s).isIndirect(0);
            if (ok)
               us.push_back(Use { x, s, v });
         }
         if (!ok)
            continue;
         if (masks.find(m) == masks.end())
            order.push_back(m);
         Mask &g = masks[m];
         g.ands.push_back(i);
         for (const Use &u : us)
         {
            Value *w = u.user->getSrc(1 - u.s);
            auto at = std::find_if(g.by.begin(), g.by.end(), [&](const Group &e) { return e.bb == u.user->bb && e.weight == w; });
            if (at == g.by.end())
               at = g.by.insert(g.by.end(), Group { u.user->bb, w, {} });
            at->uses.push_back(u);
         }
      }
   }
   for (Value *m : order) {
      Mask &g = masks[m];
      if (g.ands.size() <= g.by.size())
         continue;
      for (const Group &e : g.by) {
         std::unordered_set<Instruction *> users;
         for (const Use &u : e.uses)
            users.insert(u.user);
         Instruction *first = e.bb->getEntry();
         while (first && !users.count(first))
            first = first->next;
         assert(first);
         Instruction *a = new_Instruction(fn, OP_AND, TYPE_U32);
         a->setDef(0, new_LValue(fn, FILE_GPR));
         a->setSrc(0, e.weight);
         a->setSrc(1, m);
         e.bb->insertBefore(first, a);
         for (const Use &u : e.uses) {
            u.user->setSrc(u.s, u.word);
            u.user->setSrc(1 - u.s, a->getDef(0));
         }
      }
      removed += g.ands.size() - g.by.size();
   }
}

// Port 2010, uam patch 42 (splatterhouse-nx, 2026-12-26): the pixel's own "throw it away" test first. The Xbox 360's alpha test stands at the
// end of a translated shader, after every light, and often needs one texture and a comparison. Those few instructions and the
// discard go to the top of the program, so a quad that is thrown away whole does none of the rest. A discard only marks the
// pixel (KIL, which is a demote): it goes on as a helper while its quad lives, so the neighbours' texture levels are the same.
// A program that writes memory is left alone: a store before the test would be lost. Not done unless asked for (flags2 bit
// 2097152): what the test reads lives from the top on, one step of 8 registers more in 5 of 60 shaders, and the GLSL's pass
// earlykill (port 99) already puts the alpha test before the colour's arithmetic.
class KillFirst
{
public:
   unsigned moved = 0;
   void run(Function *);
private:
   bool slice(Instruction *, std::vector<Instruction *> &, std::unordered_set<Instruction *> &, unsigned depth);
   static bool pure(const Instruction *);
};

bool
KillFirst::pure(const Instruction *i)
{
   if (i->getPredicate() || i->flagsDef >= 0 || i->flagsSrc >= 0 || i->fixed)
      return false;
   if (i->op == OP_TEX)
      return true;
   if (i->asTex() || i->asFlow())
      return false;
   switch (i->op) {
   case OP_MOV: case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_ABS: case OP_NEG: case OP_NOT: case OP_AND:
   case OP_OR: case OP_XOR: case OP_SHL: case OP_SHR: case OP_MAX: case OP_MIN: case OP_SAT: case OP_CEIL: case OP_FLOOR:
   case OP_TRUNC: case OP_CVT: case OP_SET: case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SLCT: case OP_RCP:
   case OP_RSQ: case OP_SQRT: case OP_LG2: case OP_EX2: case OP_PREEX2: case OP_EXTBF: case OP_LINTERP: case OP_PINTERP:
      return true;
   case OP_LOAD:
      return i->src(0).getFile() == FILE_MEMORY_CONST;
   default:
      return false;
   }
}

// what an instruction needs, before it in `out`; false: something that cannot stand at the top
bool
KillFirst::slice(Instruction *i, std::vector<Instruction *> &out, std::unordered_set<Instruction *> &seen, unsigned depth)
{
   if (seen.count(i))
      return true;
   if (depth > 64 || out.size() > 96)
      return false;
   for (int s = 0; i->srcExists(s); ++s) {
      Value *v[3] = { i->getSrc(s), i->getIndirect(s, 0), i->getIndirect(s, 1) };
      for (Value *x : v) {
         if (!x || !x->asLValue())
            continue;
         Instruction *d = x->getUniqueInsn();
         if (!d || !pure(d) || !slice(d, out, seen, depth + 1))
            return false;
      }
   }
   seen.insert(i);
   out.push_back(i);
   return true;
}

void
KillFirst::run(Function *fn)
{
   BasicBlock *top = BasicBlock::get(fn->cfg.getRoot());
   std::vector<BasicBlock *> bbs;
   for (ArrayList::Iterator bi = fn->allBBlocks.iterator(); !bi.end(); bi.next())
      bbs.push_back(BasicBlock::get(reinterpret_cast<Graph::Node *>(bi.get())));
   // every way through the program goes through b, once
   const auto always = [&](BasicBlock *b) {
      std::vector<BasicBlock *> work{ top };
      std::unordered_set<BasicBlock *> seen;
      bool around = false;
      while (b != top && !work.empty()) {
         BasicBlock *w = work.back();
         work.pop_back();
         if (w == b || !seen.insert(w).second)
            continue;
         around |= !w->cfg.outgoingCount();
         for (Graph::EdgeIterator ei = w->cfg.outgoing(); !ei.end(); ei.next())
            work.push_back(BasicBlock::get(ei.getNode()));
      }
      seen.clear();
      work.clear();
      for (Graph::EdgeIterator ei = b->cfg.outgoing(); !ei.end(); ei.next())
         work.push_back(BasicBlock::get(ei.getNode()));
      while (!around && !work.empty()) {
         BasicBlock *w = work.back();
         work.pop_back();
         around |= w == b;
         if (!seen.insert(w).second)
            continue;
         for (Graph::EdgeIterator ei = w->cfg.outgoing(); !ei.end(); ei.next())
            work.push_back(BasicBlock::get(ei.getNode()));
      }
      return !around;
   };
   const auto reaches = [&](BasicBlock *from, BasicBlock *to) {
      std::vector<BasicBlock *> work{ from };
      std::unordered_set<BasicBlock *> seen;
      while (!work.empty()) {
         BasicBlock *w = work.back();
         work.pop_back();
         if (w == to)
            return true;
         if (seen.insert(w).second)
            for (Graph::EdgeIterator ei = w->cfg.outgoing(); !ei.end(); ei.next())
               work.push_back(BasicBlock::get(ei.getNode()));
      }
      return false;
   };
   for (BasicBlock *b : bbs)
      for (Instruction *i = b->getEntry(); i; i = i->next)
         if (i->op == OP_STORE || i->op == OP_ATOM || (i->op >= OP_SULDB && i->op <= OP_SUREDP) || i->op == OP_CALL)
            return;
   Instruction *place = NULL;  // the last instruction put at the top
   for (BasicBlock *b : bbs) {
      for (Instruction *i = b->getEntry(), *next; i; i = next) {
         next = i->next;
         if (i->op != OP_DISCARD || i->predSrc < 0 || i->flagsSrc >= 0)
            continue;
         std::vector<Instruction *> need;
         std::unordered_set<Instruction *> seen;
         if (!always(b) || !slice(i, need, seen, 0))
            continue;
         bool ok = true;
         for (Instruction *n : need)
            ok &= n->op != OP_TEX || n->bb == b || n->bb == top || always(n->bb);
         // What a thrown away pixel skips: at least 16 instructions more than the test itself. (Of the blocks before the test: what
         // stands after it was skipped as it was, and theirs counted that too.)
         unsigned before = 0;
         for (BasicBlock *w : bbs) {
            if (w != b && (!always(w) || !reaches(w, b)))
               continue;
            for (Instruction *j = w->getEntry(); j && j != i; j = j->next)
               before += !seen.count(j);
         }
         if (!ok || before < 16)
            continue;
         next = i->next;
         while (next && seen.count(next))
            next = next->next;
         for (Instruction *n : need) {
            if (place && n->bb == top) {  // already above the place?
               bool above = false;
               for (Instruction *j = place; j && !above; j = j->prev)
                  above = j == n;
               if (above)
                  continue;
            }
            n->bb->remove(n);
            if (place)
               top->insertAfter(place, n);
            else
               top->insertHead(n);
            place = n;
         }
         ++moved;
      }
   }
}

// Port 2011, uam patch 43 (splatterhouse-nx, 2026-12-26): work whose result is multiplied by zero, skipped. The Xbox 360 shaders do every
// light's work at every pixel and multiply it by the light's reach (a saturate) and by saturate(N.L): where one of those is 0 the
// rest of it (the normalised vectors, the power, the shadow map's 16 fetches) changes nothing, because these products are "zero
// wins" (dnz: 0 times anything, a NaN too, is 0). The pass finds, for a condition under which a value is zero (roots: r == 0 of a
// saturate or a comparison; !(x > 0) for a saturate(x) and the x > 0 tests), every instruction nothing needs then, and moves those
// into a branch; what is read after it gets 0 on the other side. Conditions are joined (any of them skips) where that pays.
// The same picture; only the sign of a zero can tell. Texture fetches are moved only when single-channel and read by
// comparisons alone (a shadow map: one level, so the level a branch would choose does not matter). Vertex shaders too. Not
// done unless asked for: flags2 bit 4194304, a pixel shader's fetches with bit 8388608 beside it.
class ZeroSkip
{
public:
   unsigned regions = 0, moved = 0;
   bool fetches = false;  // texture fetches too: right only for a map with one level and one filter
   bool run(Function *);
private:
   struct Root { int insn; bool positive; };  // r == 0, or !(x > 0); insn: the value's instruction
   struct Region { std::vector<Root> roots; std::vector<char> in; double net; };
   struct Use { int j; int s; };              // j -1: outside the block, or an instruction that is never moved

   Function *func;
   Program *prog;
   std::vector<Instruction *> ins;            // the block's body, in order
   std::unordered_map<const Instruction *, int> index;
   std::vector<std::vector<Use>> uses;
   std::vector<std::vector<int>> deps;
   std::vector<char> movable, pinned, taken;  // taken: 1 + its region

   int defOf(const Value *v) const;
   bool zeroSrc(int i, int s, const std::vector<char> &zk) const;
   void zeros(const Root &, std::vector<char> &zk) const;
   bool deadUse(const Use &, const std::vector<char> &zk) const;
   void slice(const std::vector<Root> &, std::vector<char> &) const;
   bool solve(const std::vector<Root> &, const std::vector<Region> &, Region &) const;
   bool block(BasicBlock *);
   int pressure(const std::vector<int> &order, const std::vector<Region> &) const;
   bool emit(BasicBlock *, std::vector<Region> &);
};

static bool zsZeroWins(const Instruction *i)
{
   return (i->op == OP_MUL || i->op == OP_MAD || i->op == OP_FMA) && i->dnz && i->dType == TYPE_F32 && i->sType == TYPE_F32;
}

static bool zsIsSet(const Instruction *i)
{
   return i->op == OP_SET || i->op == OP_SET_AND || i->op == OP_SET_OR || i->op == OP_SET_XOR;
}

// a comparison that is x > 0 (0 < x, -x < x and their mirrors, false with a NaN): x's source, or -1
static int zsPositiveTest(const Instruction *i)
{
   if ((i->op != OP_SET && i->op != OP_SET_AND) || i->sType != TYPE_F32)
      return -1;
   const CondCode cc = i->asCmp()->setCond;
   if (cc != CC_LT && cc != CC_GT)
      return -1;
   const int x = cc == CC_LT ? 1 : 0, z = 1 - x;
   if (i->src(x).mod || i->src(x).getFile() != FILE_GPR)
      return -1;
   if (i->src(z).mod == Modifier(NV50_IR_MOD_NEG) && i->getSrc(z) == i->getSrc(x))
      return x;
   ImmediateValue imm;
   if (!i->src(z).mod && i->src(z).getImmediate(imm) && imm.reg.data.u32 == 0)
      return x;
   return -1;
}

int
ZeroSkip::defOf(const Value *v) const
{
   const Instruction *d = v ? const_cast<Value *>(v)->getUniqueInsn() : NULL;
   const auto it = d ? index.find(d) : index.end();
   return it == index.end() ? -1 : it->second;
}

bool
ZeroSkip::zeroSrc(int i, int s, const std::vector<char> &zk) const
{
   if (!ins[i]->srcExists(s) || (ins[i]->src(s).mod & Modifier(NV50_IR_MOD_NOT)) || ins[i]->src(s).isIndirect(0))
      return false;
   const int d = defOf(ins[i]->getSrc(s));
   return d >= 0 && zk[d];
}

// zk: the values that are zero (or false) where the root says so
void
ZeroSkip::zeros(const Root &root, std::vector<char> &zk) const
{
   zk.assign(ins.size(), 0);
   const Value *x = ins[root.insn]->getDef(0);
   if (!root.positive)
      zk[root.insn] = 1;
   for (size_t k = 0; k < ins.size(); ++k) {
      const Instruction *i = ins[k];
      if (zk[k] || !i->defExists(0) || i->defExists(1) || i->getPredicate())
         continue;
      if (root.positive) {
         if (i->op == OP_SAT && i->sType == TYPE_F32 && i->dType == TYPE_F32 && !i->src(0).mod && i->getSrc(0) == x) {
            zk[k] = 1;
            continue;
         }
         const int s = zsPositiveTest(i);
         if (s >= 0 && i->getSrc(s) == x) {
            zk[k] = 1;
            continue;
         }
      }
      switch (i->op) {
      case OP_MUL:
         zk[k] = zsZeroWins(i) && (zeroSrc(k, 0, zk) || zeroSrc(k, 1, zk));
         break;
      case OP_AND:
         zk[k] = !i->srcExists(2) && (zeroSrc(k, 0, zk) || zeroSrc(k, 1, zk));
         break;
      case OP_MOV: case OP_NEG: case OP_ABS: case OP_SAT:
         zk[k] = typeSizeof(i->dType) == 4 && i->dType == i->sType && (i->op == OP_MOV || i->dType == TYPE_F32) && zeroSrc(k, 0, zk);
         break;
      case OP_SET_AND:
         zk[k] = i->srcExists(2) && zeroSrc(k, 2, zk);
         break;
      default:
         break;
      }
   }
}

// a read that changes nothing, because another factor is zero
bool
ZeroSkip::deadUse(const Use &u, const std::vector<char> &zk) const
{
   if (u.j < 0 || u.s > 1)
      return false;
   const Instruction *i = ins[u.j];
   if (i->getPredicate() || i->src(u.s).mod & Modifier(NV50_IR_MOD_NOT))
      return false;
   if (zsZeroWins(i) || (i->op == OP_AND && !i->srcExists(2)))
      return i->getSrc(0) != i->getSrc(1) && zeroSrc(u.j, 1 - u.s, zk);
   return false;
}

void
ZeroSkip::slice(const std::vector<Root> &roots, std::vector<char> &in) const
{
   in.assign(ins.size(), 0);
   std::vector<int> work;
   for (const Root &r : roots)
      work.push_back(r.insn);
   while (!work.empty()) {
      const int k = work.back();
      work.pop_back();
      if (in[k])
         continue;
      in[k] = 1;
      work.insert(work.end(), deps[k].begin(), deps[k].end());
   }
}

bool
ZeroSkip::solve(const std::vector<Root> &roots, const std::vector<Region> &made, Region &out) const
{
   const size_t n = ins.size();
   std::vector<char> sl;
   slice(roots, sl);
   for (size_t k = 0; k < n; ++k)
      if (sl[k] && taken[k])
         return false;
   std::vector<std::vector<char>> zk(roots.size());
   for (size_t c = 0; c < roots.size(); ++c)
      zeros(roots[c], zk[c]);
   std::vector<char> in(n);
   for (size_t k = 0; k < n; ++k)
      in[k] = movable[k] && !pinned[k] && !taken[k] && !sl[k];
   for (;;) {
      bool changed = false;
      for (size_t q = n; q-- > 0;) {
         if (!in[q])
            continue;
         bool keep = true, outside = uses[q].empty();
         for (const Use &u : uses[q])
            outside |= u.j < 0 || !in[u.j];
         if (outside && ins[q]->getDef(0)->reg.file != FILE_GPR)
            keep = false;
         if (keep && ins[q]->op == OP_TEX)  // read by comparisons alone, inside
            for (const Use &u : uses[q])
               keep &= u.j >= 0 && in[u.j] && ins[u.j]->op == OP_SET && ins[u.j]->sType == TYPE_F32;
         for (size_t c = 0; keep && c < roots.size(); ++c) {
            if (zk[c][q])
               continue;
            for (const Use &u : uses[q])
               if ((u.j < 0 || !in[u.j]) && !deadUse(u, zk[c])) {
                  keep = false;
                  break;
               }
         }
         if (!keep) {
            in[q] = 0;
            changed = true;
         }
      }
      if (changed)
         continue;
      // nothing outside may stand between two of its instructions (a region made before counts as one instruction)
      std::vector<char> after(n);
      std::vector<int> work;
      for (size_t k = 0; k < n; ++k)
         if (in[k])
            work.push_back(k);
      while (!work.empty()) {
         const int k = work.back();
         work.pop_back();
         for (const Use &u : uses[k]) {
            if (u.j < 0 || after[u.j] || (in[k] && in[u.j]))
               continue;
            after[u.j] = 1;
            work.push_back(u.j);
            if (taken[u.j]) {
               const std::vector<char> &m = made[taken[u.j] - 1].in;
               for (size_t t = 0; t < n; ++t)
                  if (m[t] && !after[t]) {
                     after[t] = 1;
                     work.push_back(t);
                  }
            }
         }
      }
      for (size_t k = 0; k < n; ++k) {
         if (after[k] && sl[k])
            return false;
         if (after[k] && in[k]) {
            in[k] = 0;
            changed = true;
         }
      }
      if (!changed)
         break;
   }
   double cost = 0, outs = 0;
   for (size_t k = 0; k < n; ++k) {
      if (!in[k])
         continue;
      switch (ins[k]->op) {
      case OP_TEX: cost += 8; break;
      case OP_RCP: case OP_RSQ: case OP_SQRT: case OP_LG2: case OP_EX2: case OP_SIN: case OP_COS: cost += 2; break;
      default: cost += 1; break;
      }
      for (const Use &u : uses[k])
         if (u.j < 0 || !in[u.j]) {
            outs += 1;
            break;
         }
   }
   // Each condition holds at perhaps four pixels in ten; the branch costs about six instructions and one a condition.
   out.roots = roots;
   out.in.swap(in);
   out.net = cost < 20 ? -1 : cost * (1.0 - std::pow(0.6, double(roots.size()))) - 6 - roots.size() - outs;
   return out.net > 0;
}

bool
ZeroSkip::block(BasicBlock *bb)
{
   ins.clear();
   index.clear();
   for (Instruction *i = bb->getEntry(); i; i = i->next)
      if (i->op != OP_JOIN) {
         index[i] = ins.size();
         ins.push_back(i);
      } else if (i != bb->getEntry()) {
         return false;
      }
   const size_t n = ins.size();
   if (n < 40 || n > 6000)
      return false;
   uses.assign(n, std::vector<Use>());
   deps.assign(n, std::vector<int>());
   movable.assign(n, 0);
   pinned.assign(n, 0);
   taken.assign(n, 0);
   for (size_t k = 0; k < n; ++k) {
      Instruction *i = ins[k];
      bool ok = i->defExists(0) && !i->defExists(1) && !i->fixed && !i->getPredicate() && i->flagsDef < 0 && i->flagsSrc < 0 &&
         (i->getDef(0)->reg.file == FILE_GPR || i->getDef(0)->reg.file == FILE_PREDICATE) && i->getDef(0)->reg.size <= 4 &&
         i->getDef(0)->reg.data.id < 0;
      switch (i->op) {
      case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_ABS: case OP_NEG: case OP_NOT: case OP_AND: case OP_OR:
      case OP_XOR: case OP_MAX: case OP_MIN: case OP_SAT: case OP_FLOOR: case OP_CEIL: case OP_TRUNC: case OP_CVT: case OP_SET:
      case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SLCT: case OP_RCP: case OP_RSQ: case OP_SQRT: case OP_LG2:
      case OP_EX2: case OP_PREEX2: case OP_SIN: case OP_COS: case OP_PRESIN:
         break;
      case OP_MOV:
         ok = ok && !i->subOp;
         break;
      case OP_LOAD:
         ok = ok && i->src(0).getFile() == FILE_MEMORY_CONST && !i->src(0).isIndirect(0) && !i->src(0).isIndirect(1);
         break;
      case OP_TEX:
      {
         const TexInstruction *t = i->asTex();
         ok = ok && fetches && t && t->tex.target == TEX_TARGET_2D && !t->tex.levelZero && !t->tex.derivAll && t->tex.rIndirectSrc < 0 &&
            t->tex.sIndirectSrc < 0 && !t->tex.useOffsets;
         break;
      }
      default:
         ok = false;
         break;
      }
      movable[k] = ok;
      for (int s = 0; i->srcExists(s); ++s) {
         const int d = defOf(i->getSrc(s));
         if (d >= 0) {
            deps[k].push_back(d);
            uses[d].push_back(Use { int(k), s });
         }
      }
   }
   for (size_t k = 0; k < n; ++k)  // read in another block, or by a phi
      for (int d = 0; ins[k]->defExists(d); ++d)
         for (Value::UseIterator u = ins[k]->getDef(d)->uses.begin(); u != ins[k]->getDef(d)->uses.end(); ++u)
            if (index.find((*u)->getInsn()) == index.end())
               uses[k].push_back(Use { -1, 0 });

   std::vector<Root> roots;
   std::vector<char> pos(n);
   for (size_t k = 0; k < n; ++k) {
      const Instruction *i = ins[k];
      const int x = i->op == OP_SAT && i->sType == TYPE_F32 && !i->src(0).mod ? 0 : zsPositiveTest(i);
      const int d = x >= 0 ? defOf(i->getSrc(x)) : -1;
      if (d >= 0 && !pos[d] && ins[d]->dType == TYPE_F32 && ins[d]->getDef(0)->reg.file == FILE_GPR) {
         pos[d] = 1;
         roots.push_back(Root { d, true });
      }
      if (i->defExists(0) && !i->defExists(1) && i->getDef(0)->reg.file == FILE_GPR && i->getDef(0)->reg.size == 4 &&
          ((i->saturate && i->dType == TYPE_F32) || (zsIsSet(i) && x < 0)))
         roots.push_back(Root { int(k), false });
   }
   if (roots.empty() || roots.size() > 200)
      return false;

   std::vector<Region> made;
   while (made.size() < 8) {
      Region best;
      best.net = 0;
      std::vector<Root> useful;
      for (const Root &r : roots) {
         Region g;
         if (!solve(std::vector<Root>(1, r), made, g))
            continue;
         useful.push_back(r);
         if (g.net > best.net)
            best = g;
      }
      if (useful.empty())
         break;
      while (best.roots.size() < 3) {  // another condition that skips it too
         Region more = best;
         for (const Root &r : useful) {
            bool have = false;
            for (const Root &q : best.roots)
               have |= q.insn == r.insn && q.positive == r.positive;
            if (have)
               continue;
            std::vector<Root> rs = best.roots;
            rs.push_back(r);
            Region g;
            if (solve(rs, made, g) && g.net > more.net)
               more = g;
         }
         if (more.roots.size() == best.roots.size())
            break;
         best = more;
      }
      if (best.net < 8)
         break;
      made.push_back(best);
      std::vector<char> sl;
      slice(best.roots, sl);
      for (size_t k = 0; k < n; ++k) {
         if (best.in[k])
            taken[k] = made.size();
         if (sl[k])
            pinned[k] = 1;
      }
   }
   return !made.empty() && emit(bb, made);
}

// the most registers alive at once in an order of the block (the block's own values)
int
ZeroSkip::pressure(const std::vector<int> &order, const std::vector<Region> &made) const
{
   const int n = ins.size();
   std::vector<int> flat;
   for (int item : order) {
      if (item < n) {
         flat.push_back(item);
         continue;
      }
      for (int k = 0; k < n; ++k)
         if (made[item - n].in[k])
            flat.push_back(k);
   }
   const auto gpr = [&](int k) { return ins[k]->defExists(0) && ins[k]->getDef(0)->reg.file == FILE_GPR; };
   std::vector<int> at(n), end(n + 1);
   for (size_t p = 0; p < flat.size(); ++p)
      at[flat[p]] = p;
   for (int k = 0; k < n; ++k) {
      int last = at[k];
      for (const Use &u : uses[k])
         last = std::max(last, u.j < 0 ? n : at[u.j]);
      end[last] += gpr(k);
   }
   // (values, not words: a texture's four are one here, the same in every order)
   int live = 0, most = 0;
   for (int p = 0; p < n; ++p) {
      live += gpr(flat[p]);
      most = std::max(most, live);
      live -= end[p];
   }
   return most;
}

bool
ZeroSkip::emit(BasicBlock *bb, std::vector<Region> &made)
{
   const int n = ins.size();
   // the new order: as before, a region (item n + r) where the first reader of it stands
   std::vector<int> order;
   std::vector<char> state;  // 1: on the way, 2: done
   bool cycle = false;
   std::function<void(int)> place = [&](int item) {
      if (item < n && taken[item])
         item = n + taken[item] - 1;
      if (state[item] == 2 || cycle)
         return;
      if (state[item] == 1) {
         cycle = true;
         return;
      }
      state[item] = 1;
      if (item < n) {
         for (int d : deps[item])
            place(d);
      } else {
         const Region &g = made[item - n];
         for (const Root &r : g.roots)
            place(r.insn);
         for (int k = 0; k < n; ++k)
            if (g.in[k])
               for (int d : deps[k])
                  if (!g.in[d])
                     place(d);
      }
      state[item] = 2;
      order.push_back(item);
   };
   // Two orders: everything where it stood, or the regions as early as they can be, with only what they need before them. The
   // one with the fewest registers alive at once is taken.
   std::vector<int> best;
   int bestLive = 0;
   for (int way = 0; way < 2; ++way) {
      order.clear();
      state.assign(n + made.size(), 0);
      if (way)
         for (int k = 0; k < n; ++k)
            if (taken[k])
               place(k);
      // (a region that only another block reads stands before the block's branch; the peer's pass gave the block up for one)
      const auto rest = [&]() {
         for (size_t r = 0; r < made.size(); ++r)
            place(n + r);
      };
      for (int k = 0; k < n; ++k) {
         if (taken[k])
            continue;
         if (ins[k]->fixed || ins[k]->asFlow())
            rest();
         place(k);
      }
      rest();
      if (cycle)
         return false;
      const int live = pressure(order, made);
      if (best.empty() || live < bestLive) {
         best = order;
         bestLive = live;
      }
   }
   order.swap(best);
   int last = -1;
   for (size_t o = 0; o < order.size(); ++o)
      if (order[o] >= n)
         last = o;
   for (int o = 0; o < last; ++o)
      if (order[o] < n && (ins[order[o]]->fixed || ins[order[o]]->asFlow()))
         return false;
   if (last < 0)
      return false;

   // the order of the incoming edges of the blocks after it, which their phis go by
   std::vector<std::pair<BasicBlock *, std::vector<BasicBlock *>>> succ;
   for (Graph::EdgeIterator e = bb->cfg.outgoing(); !e.end(); e.next()) {
      BasicBlock *t = BasicBlock::get(e.getNode());
      std::vector<BasicBlock *> from;
      for (Graph::EdgeIterator f = t->cfg.incident(); !f.end(); f.next())
         from.push_back(BasicBlock::get(f.getNode()));
      succ.push_back(std::make_pair(t, from));
   }
   BasicBlock *end = bb->splitBefore(ins[0], false);
   for (auto &t : succ) {
      std::vector<int> was;
      for (Graph::EdgeIterator f = t.first->cfg.incident(); !f.end(); f.next()) {
         BasicBlock *p = BasicBlock::get(f.getNode());
         was.push_back(std::find(t.second.begin(), t.second.end(), p == end ? bb : p) - t.second.begin());
      }
      for (Instruction *phi = t.first->getPhi(); phi && phi->op == OP_PHI; phi = phi->next) {
         std::vector<Value *> v;
         for (size_t s = 0; s < was.size(); ++s)
            v.push_back(phi->getSrc(was[s]));
         for (size_t s = 0; s < was.size(); ++s)
            phi->setSrc(s, v[s]);
      }
   }
   for (Instruction *i : ins)
      end->remove(i);

   BuildUtil bld(prog);
   BasicBlock *cur = bb;
   for (size_t o = 0; o < order.size(); ++o) {
      if (order[o] < n) {
         cur->insertTail(ins[order[o]]);
         continue;
      }
      const Region &g = made[order[o] - n];
      BasicBlock *then = new BasicBlock(func), *join = int(o) == last ? end : new BasicBlock(func);
      bld.setPosition(cur, true);
      Value *p = NULL;
      for (const Root &r : g.roots) {
         Value *q = bld.getSSA(1, FILE_PREDICATE);
         CmpInstruction *c = bld.mkCmp(p ? OP_SET_AND : OP_SET, r.positive ? CC_GT : CC_NEU, TYPE_U8, q, TYPE_F32, ins[r.insn]->getDef(0),
                                       bld.mkImm(0.0f), p);
         (void)c;
         p = q;
      }
      cur->joinAt = bld.mkFlow(OP_JOINAT, join, CC_ALWAYS, NULL);
      bld.mkFlow(OP_BRA, join, CC_NOT_P, p);
      cur->cfg.attach(&then->cfg, Graph::Edge::TREE);
      for (int k = 0; k < n; ++k)
         if (g.in[k]) {
            then->insertTail(ins[k]);
            if (ins[k]->op == OP_TEX)  // no level from the neighbours' coordinates, which a branch may not have made
               ins[k]->asTex()->tex.levelZero = true;
         }
      bld.setPosition(then, true);
      bld.mkFlow(OP_BRA, join, CC_ALWAYS, NULL);
      then->cfg.attach(&join->cfg, Graph::Edge::FORWARD);
      cur->cfg.attach(&join->cfg, Graph::Edge::FORWARD);
      FlowInstruction *j = new_FlowInstruction(func, OP_JOIN, NULL);
      j->fixed = 1;
      join->insertHead(j);

      Value *zero = NULL;
      for (int k = 0; k < n; ++k) {
         if (!g.in[k])
            continue;
         ++moved;
         Value *v = ins[k]->getDef(0);
         std::vector<ValueRef *> reads;
         for (Value::UseIterator u = v->uses.begin(); u != v->uses.end(); ++u) {
            const auto it = index.find((*u)->getInsn());
            if (it == index.end() || !g.in[it->second])
               reads.push_back(*u);
         }
         if (reads.empty())
            continue;
         if (!zero) {
            bld.setPosition(cur->joinAt, false);
            zero = bld.loadImm(NULL, 0u);
         }
         Instruction *phi = new_Instruction(func, OP_PHI, TYPE_U32);
         LValue *d = new_LValue(func, FILE_GPR);
         phi->setDef(0, d);
         join->insertTail(phi);
         int s = 0;
         for (Graph::EdgeIterator e = join->cfg.incident(); !e.end(); e.next())
            phi->setSrc(s++, BasicBlock::get(e.getNode()) == then ? v : zero);
         for (ValueRef *u : reads)
            u->set(d);
      }
      ++regions;
      cur = join;
   }
   return true;
}

bool
ZeroSkip::run(Function *fn)
{
   func = fn;
   prog = fn->getProgram();
   std::vector<BasicBlock *> all;
   for (IteratorRef it = fn->cfg.iteratorDFS(true); !it->end(); it->next())
      all.push_back(BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get())));
   bool any = false;
   for (BasicBlock *bb : all)
      any |= block(bb);
   return any;
}

// Port 2011, uam patch 43 (splatterhouse-nx, 2026-12-26): the light test before the shadow map's fetches. A shadowed light's shader fetches
// the map 16 times inside a branch of the game's own (is the pixel inside the map), and only the light's work after it, which
// ZeroSkip skips where the light does not reach, compares them. So: A branches to T or E, both go on to J, J branches to R or
// past it. Where every value J gets from T or E is read in R alone (or after it, on its side), T is only needed where J goes to
// R: J's test moves up into A, and A goes to T only when both hold, to E otherwise. T and E have no side effects, and T's fetches
// are those ZeroSkip may move (one channel, 2D, read by comparisons alone). On with flags2 bits 4194304 and 8388608.
class TestFirst
{
public:
   unsigned moved = 0, fetches = 0;
   bool run(Function *);
private:
   static bool pure(const BasicBlock *, bool tex);
   bool diamond(Function *, BasicBlock *A);
};

bool
TestFirst::pure(const BasicBlock *bb, bool tex)
{
   for (const Instruction *i = bb->getEntry(); i; i = i->next) {
      switch (i->op) {
      case OP_BRA:
         if (i->getPredicate() || i != bb->getExit())
            return false;
         continue;
      case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_ABS: case OP_NEG: case OP_NOT: case OP_AND: case OP_OR:
      case OP_XOR: case OP_MAX: case OP_MIN: case OP_SAT: case OP_FLOOR: case OP_CEIL: case OP_TRUNC: case OP_CVT: case OP_SET:
      case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SLCT: case OP_RCP: case OP_RSQ: case OP_SQRT: case OP_LG2:
      case OP_EX2: case OP_PREEX2: case OP_SIN: case OP_COS: case OP_PRESIN: case OP_MOV: case OP_LINTERP: case OP_PINTERP:
      case OP_SHL: case OP_SHR:
         break;
      case OP_LOAD:
         if (i->src(0).getFile() != FILE_MEMORY_CONST)
            return false;
         break;
      case OP_TEX:
      {
         const TexInstruction *t = i->asTex();
         if (!tex || !t || t->tex.target != TEX_TARGET_2D || t->tex.derivAll || t->tex.rIndirectSrc >= 0 || t->tex.sIndirectSrc >= 0 ||
             t->tex.useOffsets || i->defExists(1) || i->getDef(0)->reg.size > 4)
            return false;
         break;
      }
      default:
         return false;
      }
      if (i->fixed || i->getPredicate())
         return false;
   }
   return true;
}

bool
TestFirst::diamond(Function *fn, BasicBlock *A)
{
   Instruction *bra = A->getExit();
   if (!bra || bra->op != OP_BRA || bra->cc != CC_NOT_P || !bra->getPredicate() || A->cfg.outgoingCount() != 2)
      return false;
   BasicBlock *E = bra->asFlow()->target.bb, *T = NULL;
   for (Graph::EdgeIterator e = A->cfg.outgoing(); !e.end(); e.next())
      if (BasicBlock::get(e.getNode()) != E)
         T = BasicBlock::get(e.getNode());
   if (!T || !E || T->cfg.outgoingCount() != 1 || T->cfg.incidentCount() != 1)
      return false;
   BasicBlock *J = BasicBlock::get(T->cfg.outgoing().getNode());
   if (J->cfg.incidentCount() != 2 || J == A || J->cfg.outgoingCount() != 2)
      return false;
   if (E != J && (E->cfg.outgoingCount() != 1 || E->cfg.incidentCount() != 1 || BasicBlock::get(E->cfg.outgoing().getNode()) != J ||
                  !pure(E, false)))
      return false;
   if (!pure(T, true))
      return false;
   Instruction *test = J->getExit();
   if (!test || test->op != OP_BRA || test->cc != CC_NOT_P || !test->getPredicate())
      return false;
   BasicBlock *past = test->asFlow()->target.bb, *R = NULL;
   for (Graph::EdgeIterator e = J->cfg.outgoing(); !e.end(); e.next())
      if (BasicBlock::get(e.getNode()) != past)
         R = BasicBlock::get(e.getNode());
   if (!R || R->cfg.incidentCount() != 1)
      return false;

   // the blocks that can be reached without going through R
   std::vector<BasicBlock *> work(1, BasicBlock::get(fn->cfg.getRoot()));
   std::unordered_map<const BasicBlock *, bool> around;
   while (!work.empty()) {
      BasicBlock *b = work.back();
      work.pop_back();
      if (b == R || around[b])
         continue;
      around[b] = true;
      for (Graph::EdgeIterator e = b->cfg.outgoing(); !e.end(); e.next())
         work.push_back(BasicBlock::get(e.getNode()));
   }
   std::unordered_map<const Value *, bool> joined;
   for (Instruction *phi = J->getPhi(); phi && phi->op == OP_PHI; phi = phi->next) {
      joined[phi->getDef(0)] = true;
      for (Value::UseIterator u = phi->getDef(0)->uses.begin(); u != phi->getDef(0)->uses.end(); ++u) {
         const Instruction *i = (*u)->getInsn();
         if (!i || !i->bb)
            return false;
         if (i->op == OP_PHI) {
            int s = 0;
            for (Graph::EdgeIterator e = i->bb->cfg.incident(); !e.end(); e.next(), ++s)
               if (&i->src(s) == *u && around.count(BasicBlock::get(e.getNode())))
                  return false;
         } else if (around.count(i->bb)) {
            return false;
         }
      }
   }
   unsigned tex = 0, size = 0;
   for (Instruction *i = T->getEntry(); i; i = i->next, ++size) {
      if (i->op != OP_TEX)
         continue;
      ++tex;
      std::vector<Value *> reads(1, i->getDef(0));
      for (size_t r = 0; r < reads.size(); ++r)
         for (Value::UseIterator u = reads[r]->uses.begin(); u != reads[r]->uses.end(); ++u) {
            Instruction *k = (*u)->getInsn();
            if (r == 0 && k->op == OP_PHI && k->bb == J)
               reads.push_back(k->getDef(0));
            else if (k->op != OP_SET || k->sType != TYPE_F32)
               return false;
         }
   }
   if (tex < 2 && size < 24)
      return false;

   // the test: comparisons joined by and, and what they need
   std::vector<Instruction *> chain;
   for (Value *p = test->getPredicate(); p;) {
      Instruction *c = p->getUniqueInsn();
      if (!c || c->bb != J || (c->op != OP_SET && c->op != OP_SET_AND) || c->defExists(1) || c->getPredicate() ||
          c->getDef(0)->reg.file != FILE_PREDICATE)
         return false;
      chain.push_back(c);
      p = c->op == OP_SET_AND ? c->getSrc(2) : NULL;
      if (p && c->src(2).mod)
         return false;
   }
   std::unordered_map<const Instruction *, bool> need;
   std::vector<Instruction *> todo(chain);
   while (!todo.empty()) {
      Instruction *i = todo.back();
      todo.pop_back();
      if (need[i])
         continue;
      need[i] = true;
      switch (i->op) {
      case OP_ADD: case OP_SUB: case OP_MUL: case OP_MAD: case OP_FMA: case OP_ABS: case OP_NEG: case OP_NOT: case OP_AND: case OP_OR:
      case OP_XOR: case OP_MAX: case OP_MIN: case OP_SAT: case OP_FLOOR: case OP_CEIL: case OP_TRUNC: case OP_CVT: case OP_SET:
      case OP_SET_AND: case OP_SET_OR: case OP_SET_XOR: case OP_SLCT: case OP_RCP: case OP_RSQ: case OP_SQRT: case OP_LG2:
      case OP_EX2: case OP_PREEX2: case OP_MOV: case OP_LINTERP: case OP_PINTERP: case OP_SHL: case OP_SHR:
      case OP_TEX: case OP_TXB: case OP_TXL:  // (the normal map: A and J are the same pixels, so its level is too)
         break;
      case OP_LOAD:
         if (i->src(0).getFile() == FILE_MEMORY_CONST)
            break;
         return false;
      default:
         return false;
      }
      if (i->fixed || i->getPredicate() || i->flagsDef >= 0 || i->flagsSrc >= 0)
         return false;
      for (int s = 0; i->srcExists(s); ++s)
         for (int d = -1; d < 2; ++d) {
            Value *v = d < 0 ? i->getSrc(s) : i->getIndirect(s, d);
            if (!v || (v->reg.file != FILE_GPR && v->reg.file != FILE_PREDICATE))
               continue;
            if (joined.count(v))
               return false;
            Instruction *from = v->getUniqueInsn();
            if (!from)
               return false;
            if (from->bb == J)
               todo.push_back(from);
         }
   }

   for (Instruction *i = J->getEntry(), *next; i; i = next) {
      next = i->next;
      if (need.count(i)) {
         J->remove(i);
         A->insertBefore(bra, i);
      }
   }
   BuildUtil bld(fn->getProgram());
   bld.setPosition(bra, false);
   Value *p = bra->getPredicate();
   for (size_t c = chain.size(); c-- > 0;) {
      Value *q = bld.getSSA(1, FILE_PREDICATE);
      CmpInstruction *n = bld.mkCmp(OP_SET_AND, chain[c]->asCmp()->setCond, TYPE_U8, q, TYPE_F32, chain[c]->getSrc(0), chain[c]->getSrc(1), p);
      n->sType = chain[c]->sType;
      n->ftz = chain[c]->ftz;
      n->dnz = chain[c]->dnz;
      n->src(0).mod = chain[c]->src(0).mod;
      n->src(1).mod = chain[c]->src(1).mod;
      p = q;
   }
   bra->setPredicate(CC_NOT_P, p);
   for (Instruction *i = T->getEntry(); i; i = i->next)
      if (i->op == OP_TEX)  // as ZeroSkip: no level from neighbours that may not have made their coordinates
         i->asTex()->tex.levelZero = true;
   ++moved;
   fetches += tex;
   return true;
}

bool
TestFirst::run(Function *fn)
{
   std::vector<BasicBlock *> all;
   for (IteratorRef it = fn->cfg.iteratorDFS(true); !it->end(); it->next())
      all.push_back(BasicBlock::get(reinterpret_cast<Graph::Node *>(it->get())));
   bool any = false;
   for (BasicBlock *bb : all)
      any |= diamond(fn, bb);
   return any;
}
