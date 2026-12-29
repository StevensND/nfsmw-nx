// Port 1538 (2026-12-27, renut_unseen_passes): the order of a depth of field's passes, and when its blurs may be drawn in part.
//
// One or two blurs, each a draw over a whole target that is then resolved into one texture (a second reads what the first left
// there), and right after them a mix that reads that texture. The mix alone knows the depths for which it takes nothing of it, and
// it comes last: so the first blur of a chain that was seen in the frames before is drawn behind a mask whose interval is filled
// in at the mix, while the command list is still open. Anything that is not as before leaves the interval empty: drawn whole.
//
// Port 1549: a mix may take nothing of the texture whatever the depth is (UnseenMix::none: the weight's constants are 0). Then it does not
// matter from where the blurs read either: Beautiful Katamari draws both of its with coordinates from 0 to 2, and never shows them.
//
// Port 1730: what was left out can be drawn later (UnseenKept).
//
// Only the order is here, over addresses and numbers: tools/tests/unseen_chain_test.cpp runs it against a list of draws,
// resolves and clears whose pictures are worked out.
#pragma once

#include <cstdint>
#include <memory>
#include <utility>

namespace renut::gpu {

struct UnseenBlur {
  const void *target = nullptr, *reads = nullptr;  // its target, and the one texture it samples
  uint64_t shader = 0;
  int reach = -1;  // how far from its own pixel it reads, in texels of a texture of the target's size; below 0: anywhere
};
struct UnseenMix {
  const void *soft = nullptr;                               // the blurred texture
  const void *depth = nullptr, *depth_image = nullptr;  // the depth's, and the image that is sampled
  int reach = 0;        // how far from its own pixel it reads both
  bool some = false;    // there are depths for which it does not look at 'soft'
  bool none = false;    // it looks at 'soft' at none ('depth' and 'reach' are of no use then)
};

class UnseenChain {
 public:
  static constexpr int kPasses = 2;
  static constexpr int kSeen = 3;          // frames in a row that show a chain before one is drawn behind a mask
  static constexpr uint64_t kPause = 240;  // frames without a mask after the blurred texture was read once more
  static constexpr int kAnywhere = 1 << 20;  // a border no mask has: the mix must need nothing

  // A blur is about to be drawn as draw 'draw' of list 'list'. Which of a chain's it is; 0: a chain begins with it.
  int Blur(const UnseenBlur &b, uint64_t list, uint64_t draw) {
    const bool second = passes_ == 1 && draw == draw_ + 1 && b.target == blur_[0].target && texture_ && b.reads == texture_;
    if (!second) {
      passes_ = resolves_ = left_ = own_ = 0;
      texture_ = nullptr;
      masked_ = false;
      list_ = list;
    }
    blur_[passes_++] = b;
    draw_ = draw;
    writes_ = ~uint64_t(0);
    return passes_ - 1;
  }
  // Port 1730: the blur last told is recorded, and its target has been written 'writes' times.
  void Drawn(uint64_t writes) { writes_ = writes; }
  // The blur last told is drawn behind the mask: made with 'border' texels around each tile, from this depth; or, with a border below 0,
  // one mask for all, that only a mix without need of anything takes away.
  void Masked(int border, const void *depth_image) {
    masked_ = true;
    border_ = border;
    depth_image_ = depth_image;
  }
  bool masked() const { return passes_ && masked_; }
  int passes() const { return passes_; }
  const UnseenBlur &pass(int i) const { return blur_[i]; }

  void Resolve() { resolves_ += passes_ != 0; }  // a resolve into any texture, at its start
  void Left(const void *target, const void *texture, uint64_t writes) {  // it was left in the target's image, whole
    if (passes_ && target == blur_[0].target && left_ + 1 == passes_ && (!texture_ || texture == texture_)) {
      texture_ = texture;
      ++left_;  // (any other resolve stays one too many)
      own_ += writes == writes_;
    }
  }
  // Port 1730: whether what was resolved is what the blurs drew: a clear of the target between the two is no draw.
  bool Own() const { return passes_ && own_ == passes_; }
  const void *texture() const { return passes_ ? texture_ : nullptr; }  // the blurred one

  // A mix is about to be drawn: whether nothing but the chain's own passes was drawn since its first blur and nothing but their
  // resolves made, so that only it, the second blur and the blurred texture have seen the blurs' pixels. 'border': how many texels
  // around a tile it takes to know that nothing of the tile is used.
  bool Mix(const UnseenMix &m, uint64_t list, uint64_t draw, int &border) const {
    if (!passes_ || list != list_ || draw != draw_ + 1 || resolves_ != passes_ || left_ != passes_ || m.soft != texture_ ||
        (!m.none && (!m.depth || m.reach < 0)))
      return false;
    border = m.none ? 0 : passes_ == 2 && blur_[1].reach < 0 ? kAnywhere : 2 * m.reach + (passes_ == 2 ? blur_[1].reach : 0);
    return true;
  }
  // Whether the mask drawn for the chain is the one 'm' wants.
  bool MaskFits(const UnseenMix &m, int border) const {
    return masked() && (m.none || (border <= border_ && m.depth_image == depth_image_));
  }

 private:
  UnseenBlur blur_[kPasses];
  int passes_ = 0, resolves_ = 0, left_ = 0, own_ = 0, border_ = 0;
  bool masked_ = false;
  uint64_t list_ = 0, draw_ = 0, writes_ = 0;
  const void *texture_ = nullptr, *depth_image_ = nullptr;
};

// Port 1548: whether the mix, its textures bound, reads the depth the mask was made from: its image now is the mask's, and the GPU wrote
// it. (Only a resolve changes such a one, and Mix has counted those. One that the CPU wrote may have been loaded anew into the same image
// when the mix's textures were bound: the blurs are drawn whole then.)
constexpr bool UnseenDepthHolds(bool gpu_written, const void *now, const void *seen) { return gpu_written && now == seen; }

// The chain the last frames showed.
struct UnseenLearned {
  const void *target = nullptr, *reads = nullptr, *depth = nullptr;
  uint64_t shader = 0;
  uint64_t frame = 0, pause_until = 0;
  int border = 0, seen = 0;
  bool none = false;  // its mixes took nothing: one mask for all, no depth looked at

  // A chain stood at its mix ('some': with depths it does not need the blur for; 'none': it needs it for no depth).
  void Note(const UnseenBlur &first, const UnseenMix &m, int with_border, uint64_t now) {
    const bool same = target == first.target && reads == first.reads && shader == first.shader && none == m.none &&
                      (none || (depth == m.depth && border >= with_border &&
                                (border < UnseenChain::kAnywhere) == (with_border < UnseenChain::kAnywhere)));
    if (!same || now > frame + 1)
      seen = 0;
    target = first.target;
    reads = first.reads;
    shader = first.shader;
    depth = m.none ? nullptr : m.depth;
    none = m.none;
    border = same ? border : with_border;
    frame = now;
    seen = m.none || (m.some && with_border < UnseenChain::kAnywhere) ? seen + (seen < UnseenChain::kSeen) : 0;
  }
  // Whether a chain that begins with 'b' is drawn behind a mask.
  bool Expects(const UnseenBlur &b, uint64_t now) const {
    return seen >= UnseenChain::kSeen && now <= frame + 1 && now >= pause_until && b.target == target && b.reads == reads && b.shader == shader;
  }
  void Pause(uint64_t now) { pause_until = now + UnseenChain::kPause; }
};

// Port 1730 (2026-12-27): a blurred texture with parts that were not drawn, read once more when its list is gone. The picture its first
// blur read is kept until then, in the image it is in: that is shared (port 1534's 'sharers': nobody writes it or gives it to a target; a
// resolve into its texture goes into another image), and the blurs are drawn from it after all. One chain is kept at a time.
// 'Image' has 'unseen' (parts of it were not drawn) and 'sharers' (who has it beside the first): DepthImage, or the test's.
template <class Image>
class UnseenKept {
 public:
  using Ptr = std::shared_ptr<Image>;
  enum class Read { kTakeBack, kDraw, kLost };
  static constexpr int kWaits = 8;

  // Whether somebody may still ask for the parts that were left out: no other chain is drawn in part until then.
  bool Live() const {
    const Ptr soft = soft_.lock();
    return soft && soft->unseen;
  }
  // Another chain could be drawn in part, were it not Live(). A game with two such textures writes this one again soon; one that has
  // no more use for it never does: after so many times in a row its blurs are to be drawn (true), and the next chain is free.
  bool Waited() { return ++waits_ > kWaits; }
  Ptr soft() const { return soft_.lock(); }
  bool holds() const { return source_ != nullptr; }
  const Ptr &source() const { return source_; }

  // A chain is drawn in part in list 'list': 'soft' has its picture, made from the one in 'source'. Not while Live().
  // Drop's answer for what was kept before.
  Ptr Keep(const Ptr &soft, const Ptr &source, uint64_t list) {
    Ptr old = Drop();
    soft->unseen = true;
    ++source->sharers;
    soft_ = soft;
    source_ = source;
    list_ = list;
    return old;
  }
  // 'image', which has parts that were not drawn, is about to be read; 'list': the open one, 0 with none. kTakeBack: the interval
  // of its mask can still be written; kDraw: its blurs are to be drawn from source() now. Then Drop.
  Read Reads(Image &image, uint64_t list) {
    image.unseen = false;
    if (!source_ || soft_.lock().get() != &image)
      return Read::kLost;
    return list && list == list_ ? Read::kTakeBack : Read::kDraw;
  }
  // The kept picture is let go of: it comes back if nobody else has it.
  Ptr Drop() {
    soft_.reset();
    waits_ = 0;
    Ptr source = std::exchange(source_, nullptr);
    if (!source || !source->sharers)
      return source;
    --source->sharers;
    return nullptr;
  }

 private:
  std::weak_ptr<Image> soft_;
  Ptr source_;
  uint64_t list_ = 0;
  int waits_ = 0;
};

}  // namespace renut::gpu
