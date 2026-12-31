// Port 1342 (FSR 3.1, 2026-12-27): see fsr3_scene.h.
#include "renut_engine/gpu/render/fsr3_scene.h"

#include <array>
#include <chrono>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/made_at_start.h>  // port 1928

#include "renut_engine/gpu/log.h"
#include "renut_engine/gpu/render/fsr3_record.h"
#include "renut_engine/gpu/render/surfaces.h"
#include "renut_engine/gpu/render/textures.h"

REXCVAR_DEFINE_STRING(renut_fsr3_scene, "", "Renut",
                      "Port 1342: what FSR 3.1 is told of the game's scene, items separated by semicolons: "
                      "wvp=FIRST[ rows| columns] the vertex shader registers of the world-view-projection matrix (columns: "
                      "clip = x * c0 + y * c1 + z * c2 + c3); vs=HASH:FIRST[ rows| columns] a vertex shader that has it "
                      "elsewhere; flat=HASH,... vertex shaders that draw no scene; world=HASH,... vertex shaders that draw only "
                      "what never moves; bones=FIRST-LAST a skinned shader's registers; metre=UNITS. Empty: each shader's "
                      "registers are searched for a matrix of a perspective projection's form (render/fsr3_rules.h)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(renut_fsr3_jitter, true, "Renut",
                    "Port 1342: with FSR 3.1, the scene is drawn shifted by a part of a pixel, another one each frame (by the "
                    "viewport). Off: not shifted; the upscaler then has nothing to make detail of (a test)");
REXCVAR_DEFINE_BOOL(renut_fsr3_camera_motion, true, "Renut",
                    "Port 1342: with FSR 3.1, the camera's motion out of the draws' matrices. Off: the camera is taken to stand "
                    "still (a test: the picture smears where it moves)");

REXCVAR_DEFINE_BOOL(renut_fsr3_objects, true, "Renut",
                    "Port 1344: with FSR 3.1, a draw that moves otherwise than the camera has it is drawn once more, into a target of "
                    "motion vectors, with a pixel shader of twelve instructions (none of the others is). Off: such a thing gets "
                    "the camera's motion (it loses its history, and is less sharp while it moves). In-run A/B 667");

REXCVAR_DEFINE_DOUBLE(renut_fsr3_objects_px, 0.02, "Renut",
                      "Port 1344: from how many pixels a frame on (of the scene's own size) a draw counts as moving by itself. 0.3 "
                      "until 2026-12-27: what drifted slower lagged, 0.5 to 2.6 dB worse offline");

REXCVAR_DEFINE_BOOL(renut_fsr3_taken_depth, true, "Renut",
                    "Port 1342: with FSR 3.1, a scene whose depth was resolved and cleared before the upscale: its depth is read from "
                    "the image the resolved texture took over (banjo_deko3d_depth_handover), no copy. Off: such a frame gets the "
                    "upscale of renut_fsr3_fallback");

namespace renut::gpu::fsr3 {

float g_jitter_x = 0.0f, g_jitter_y = 0.0f;
bool g_moves = false;
float g_move_rows[12] = {};
uint32_t g_move_as = 0;
bool g_move_shares = false;
Mat4 g_move_clip{};
SameMotions g_same;
Bounds::Rect g_move_in;
uint64_t g_serial = kNoSerial;
Marks g_marks;
StencilDraws g_stencil_draws[kTracks];
bool g_marks_and_draws = false, g_marks_out = false;

namespace {

constexpr uint32_t kMaxDraws = 4096;   // a frame's draws kept (those past it are drawn as ever, and not matched)
constexpr uint32_t kMaxGroups = 16;    // passes a frame: a depth target between two whole clears
constexpr uint32_t kMaxPairs = 48;     // draws the camera is found by
constexpr uint32_t kSearchTries = 48;  // draws of a shader searched for its matrix before it is said to have none
constexpr uint64_t kNever = ~uint64_t(0);
static_assert(kNoSerial == kNever);

struct Kept {
  uint64_t key = 0, mesh = 0;
  float m[16];
  Form form = Form::kColumns;
  uint8_t group = 0, view = 0;
  bool world = false;
};
struct Group {
  HostSurface *depth = nullptr;  // (compared; read only once SurfaceAliveLocked has it)
  DepthPass pass;
  std::weak_ptr<DepthImage> taken;  // the image a texture took with this pass in it
  uint32_t taken_by = 0;            // that texture's address
  float cleared_to = -1.0f;         // port 1867: what its target was cleared to, whole, before this scene's first draw there; -1: it was not
  uint32_t pass_number = 0;         // port 1976: Track::passes of its first draw; 0: into another target than the last frame's scene
  Views views;  // of its draws with a perspective matrix
};
// Port 1867: where on a depth target draws wrote since it was cleared, for a scene laid over another: nothing else of the picture can be its own.
struct Wrote {
  const HostSurface *depth = nullptr;  // (compared)
  uint64_t image = 0;
  bool cleared = false;  // that image, whole, since: the next draw begins anew; what was drawn counts on if a texture had taken it
  Bounds in;
};
struct Frame {
  uint64_t number = kNever;
  std::array<Wrote, 4> wrote;
  uint32_t wrote_count = 0;  // past their number: not known, the whole picture
  std::vector<Kept> draws;
  Group groups[kMaxGroups];
  uint32_t group_count = 0;
  bool ran = false, taken = false, fresh = false;
  HostSurface *scene = nullptr;  // the depth target the upscaler took (compared, never read)
  uint32_t group = 0;            // the scene's, once taken
  std::array<uint8_t, kMostParts> parts{};  // and its views with a camera of their own (one but for a split screen: port 1867)
  std::array<Window, kMostParts> windows;
  uint32_t part_count = 0;
  float jitter[2] = {};
  uint32_t size[4] = {};
};
// What is known of a vertex shader.
struct Shader {
  Place place;          // first < 0: none found yet
  uint32_t tries = 0;
  bool flat = false, world = false, given = false;
  bool asked = false, skinned = false;  // (port 1344) reads all of the description's bones
};
struct Numbers {
  uint32_t frames = 0, ran = 0, fresh = 0, draws = 0, matched = 0, jittered = 0, agree = 0, groups = 0, score = 0, second = 0;
  uint32_t moving = 0;  // draws drawn once more for their vectors
  uint32_t numbers = 0, numbers_most = 0, numbers_room = 0, together = 0;  // port 1978: of marked scenes: given, the most in one, of how many; draws that had an earlier thing's
  uint32_t marked = 0, marks_tried = 0;  // port 1976: scenes whose things were marked and not drawn once more; marked and drawn as well
  uint32_t steps = 0;   // frames whose history went on from another render size
  double microseconds = 0.0;
  struct Found { uint32_t agree, groups, score, second; };
  double motion = 0.0;  // the camera's at the picture's middle, pixels
  uint32_t others = 0, others_draws = 0;  // a frame's further scenes, and their draws
  Bounds::Rect others_in;                 // where the last of them was drawn
  uint32_t taken = 0;   // frames whose depth was read from the texture that took it
  const char *why = nullptr;
  uint32_t overs = 0, overs_fresh = 0, overs_draws = 0;  // port 1867: the scenes over the main one that ran, those without history, their draws
  uint32_t parts = 0;                                    // the main ones' parts (a split screen's)
  const char *over_why = nullptr;
};

// What is kept of one scene from frame to frame. FSR 3.1 has one, the first, for the scene with the most draws (SceneTurn); TAA one for each of a
// frame's scenes, by their order in it (port 1867).
struct Track {
  Frame now, before;
  uint32_t index = 0;   // the jitter's place in its round
  uint32_t phases = 1;
  HostSurface *scene = nullptr;  // the scene's depth target as of the last frame upscaled (compared, never read)
  std::array<float, 4> scene_view{};  // and its viewport
  Window scene_window;                // the same, as a part of the target
  // Port 1867: the viewports of its scene, the parts' first, and whether each is one.
  struct Seen {
    std::array<float, 4> rect{};
    bool part = false;
  };
  std::array<Seen, Views::kMost> seen;
  uint32_t seen_count = 0;
  MovingKeys moving;                  // port 1344: the last frame's draws that moved by themselves (places in before.draws)
  uint64_t moving_frame = kNever;     // that frame
  PassCount passes;                   // port 1976: of this frame's draws into 'scene'
  uint32_t scene_pass = 0;            // the one the last frame's picture was made of; 0: not known
  MarksTrial marks;
  bool turned = false;                // another scene has the record now: the history is another one's
};
rex::MadeAtStart<std::array<Track, kTracks>> g_tracks;  // (port 1928: 60 KB that lay in the program for a few frame numbers of ~0 and counts of 1)
Track *g_took = &g_tracks[0];  // the scene taken last (RanLocked)
// The frame itself.
struct Picture {
  uint64_t number = kNever;
  std::array<uint32_t, SceneTurn::kScenes> scene_draws{};  // the draws before each upscale of the frame
  uint32_t scenes = 0, drawn = 0;                          // the upscales so far; the draws since the last
  Bounds drawn_in;                                         // and where those were (port 1866)
  uint32_t looked = 1;  // port 1867: that many of its scenes have their draws looked at: as many as the last frame that had one had, and one more
                        // is found by its composite
  WholeClears clears;
} g_picture;
std::unordered_map<uint64_t, Shader> g_shaders;
Shader *g_last_shader = nullptr;
uint64_t g_last_hash = 0;
Numbers g_numbers;
SceneTurn g_turn;
std::string g_passes;        // one frame's passes in words, for the 10 s line
std::string g_own;           // and its draws that moved by themselves
std::string g_unshifted;     // port 1867: and the draws of scenes over the main one that have no perspective matrix, as far as is known
uint32_t g_unshifted_count = 0;
bool g_passes_due = true;

const SceneText &Text() {
  static const SceneText text = [] {
    const std::string s = REXCVAR_GET(renut_fsr3_scene);
    SceneText t = ParseScene(s);
    for (const std::string &bad : t.bad)
      RGPU_WARN("[renut] FSR 3.1: renut_fsr3_scene: \"{}\" is not one of its items: left out", bad);
    if (!s.empty())
      RGPU_INFO("[renut] FSR 3.1: the scene's description \"{}\"", s);
    return t;
  }();
  return text;
}

bool ReadMatrix(const SceneDraw &d, int first, float out[16]) {
  if (first < 0 || first > 252)
    return false;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint8_t *r = d.reg(d.constants, uint32_t(first) + i);
    if (!r)
      return false;
    uint32_t w[4];
    std::memcpy(w, r, 16);
    for (uint32_t k = 0; k < 4; ++k) {
      w[k] = __builtin_bswap32(w[k]);
      std::memcpy(&out[i * 4 + k], &w[k], 4);
    }
  }
  return true;
}

// The draw's matrix, when it is one of a perspective view.
bool MatrixOf(const SceneDraw &d, Shader &s, float m[16], Form &form, Perspective &p) {
  const auto test = [&](int first, bool known, Form want) {
    if (!ReadMatrix(d, first, m))
      return false;
    for (Form f : {want, want == Form::kRows ? Form::kColumns : Form::kRows}) {
      p = PerspectiveOf(FromRegisters(m, f));
      if (p.ok) {
        form = f;
        return true;
      }
      if (known)
        return false;
    }
    return false;
  };
  if (s.place.first >= 0) {
    if (!test(s.place.first, s.place.form_known, s.place.form))
      return false;
    s.place.form = form;
    s.place.form_known = true;
    return true;
  }
  if (s.given || s.tries >= kSearchTries)
    return false;
  ++s.tries;
  // The registers most games have it in, then every fourth, then every one the shader reads.
  for (int step : {4, 1}) {
    for (int first = 0; first <= (step == 4 ? 252 : 60); first += step) {
      if (step == 1 && first % 4 == 0)
        continue;
      if (d.vs_used) {
        bool all = true;
        for (int r = first; r < first + 4 && all; ++r)
          all = (d.vs_used[r / 32] >> (r % 32)) & 1;
        if (!all)
          continue;
      }
      if (test(first, false, Form::kColumns)) {
        s.place.first = int16_t(first);
        s.place.form = form;
        s.place.form_known = true;
        RGPU_INFO("[renut] FSR 3.1: vertex shader {:016X} has the scene's matrix in c{} ({})", d.vs_hash, first,
                  form == Form::kRows ? "rows" : "columns");
        return true;
      }
    }
  }
  return false;
}

Shader &ShaderOf(uint64_t hash) {
  if (g_last_shader && g_last_hash == hash)
    return *g_last_shader;
  auto [it, made] = g_shaders.try_emplace(hash);
  if (made) {
    const SceneText &text = Text();
    if (const Place *p = text.PlaceOf(hash)) {
      it->second.place = *p;
      it->second.given = true;
    }
    it->second.flat = Listed(text.flat, hash);
    it->second.world = Listed(text.world, hash);
  }
  g_last_shader = &it->second;  // (an unordered_map's elements stay where they are)
  g_last_hash = hash;
  return it->second;
}

// A skinned draw's matrix with its first bone's (port 1344): the thing's own motion rather than its root's alone. The limbs
// that move against that bone keep its motion.
void TakeBone(const SceneDraw &d, Shader &s, Kept &k) {
  const SceneText &text = Text();
  if (!s.asked) {
    s.asked = true;
    s.skinned = text.bones_first >= 0 && text.bones_last >= text.bones_first + 2 && text.bones_last < 256 && d.vs_used;
    for (int r = text.bones_first; s.skinned && r <= text.bones_last; ++r)
      s.skinned = (d.vs_used[r / 32] >> (r % 32)) & 1;
  }
  if (!s.skinned)
    return;
  float r[16];
  Mat4 bone;
  if (!ReadMatrix(d, text.bones_first, r) || !BoneOf(r, bone))
    return;
  const Mat4 m = Mul(FromRegisters(k.m, k.form), bone);
  k.form = Form::kRows;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      k.m[i * 4 + j] = float(m[i][j]);
}

SceneUse g_use;  // port 1866

bool ObjectsOn() { return g_use.objects && REXCVAR_GET(renut_fsr3_objects) != AbOffLocked(667); }

double SecondsNow() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void Report(int seconds);

// The frame before was upscaled, and is near enough.
bool BeforeCounts(const Track &t, uint64_t frame) { return t.before.ran && frame - t.before.number <= kGap; }

void BeginPicture(uint64_t frame) {
  // Its line of numbers every 10 s.
  static double since = SecondsNow();
  if (const double now = SecondsNow(); now - since >= 10.0) {
    Report(int(now - since));
    since = now;
  }
  Picture &p = g_picture;
  if (g_turn.Next(p.scene_draws, p.scenes)) {
    g_tracks[0].turned = !g_use.every;  // (each scene has its own else, by its place)
    RGPU_INFO("[renut] {}: the frame's scene number {} has the most draws: it is the one {} now", g_use.name, g_turn.turn + 1,
              g_use.every ? "the others are laid over" : "with the history");
  }
  if (p.scenes)
    p.looked = std::min(p.scenes, kTracks);
  p.number = frame;
  p.scene_draws = {};
  p.scenes = p.drawn = 0;
  p.drawn_in = {};
  p.clears.Forget();
  ++g_numbers.frames;
}

// The track's first draw or its upscale in this frame.
void BeginFrame(Track &t, uint64_t frame) {
  if (t.now.ran || frame - t.before.number > kGap)  // (frames without a scene between two that have one are passed over)
    std::swap(t.now, t.before);
  t.now.number = frame;
  t.now.draws.clear();
  t.now.group_count = t.now.wrote_count = 0;
  t.now.ran = t.now.taken = t.now.fresh = false;
  if (std::exchange(t.turned, false)) {
    t.before.ran = false;  // (what was upscaled then is another scene)
    t.moving_frame = kNever;
  }
  t.now.scene = nullptr;
  t.passes = {};
  t.now.jitter[0] = t.now.jitter[1] = 0.0f;
  if (t.moving_frame != t.before.number)
    t.moving.Clear();  // (its places are another frame's)
  t.moving.Rewind();
  std::copy(std::begin(t.before.size), std::end(t.before.size), t.now.size);
  // Only after a frame that was upscaled: a menu's or a loading screen's picture is not shaken.
  if (BeforeCounts(t, frame) && REXCVAR_GET(renut_fsr3_jitter)) {
    const auto j = Jitter(t.index++, t.phases);
    t.now.jitter[0] = j[0] * g_use.jitter;
    t.now.jitter[1] = j[1] * g_use.jitter;
  }
}

// Whose the draws are that come now; null: nobody looks at them (what is drawn behind the frame's last scene is its interface).
Track *TrackLocked() {
  const Picture &p = g_picture;
  if (g_use.every)
    return p.scenes < p.looked ? &g_tracks[p.scenes] : nullptr;
  return p.scenes < g_turn.turn || (g_tracks[0].now.taken && g_tracks[0].now.number == p.number) ? nullptr : &g_tracks[0];
}
// Port 1867: a draw of a scene over the main one: where it writes depth; and, for the line of a frame's passes, what it is when it has no matrix.
void NoteOver(Frame &now, const SceneDraw &d, const Shader &shader, bool perspective) {
  if (d.depth_write) {
    const uint32_t known = std::min(now.wrote_count, uint32_t(now.wrote.size()));
    uint32_t i = 0;
    while (i < known && now.wrote[i].depth != d.depth)
      ++i;
    if (i == now.wrote.size()) {
      now.wrote_count = i + 1;
    } else {
      if (i == known || now.wrote[i].image != d.depth->generation || now.wrote[i].cleared)
        now.wrote[i] = {d.depth, d.depth->generation, false, {}};
      now.wrote_count = std::max(now.wrote_count, i + 1);
      now.wrote[i].in.Add(d.viewport->x, d.viewport->y, d.viewport->width, d.viewport->height);
    }
  }
  if (!g_passes_due || (perspective ? d.depth_write : false) || g_unshifted_count >= 16) [[likely]]
    return;
  ++g_unshifted_count;
  g_unshifted += fmt::format(" {}: vertex shader {:016X} at {:.0f},{:.0f} {:.0f}x{:.0f}, depth control {:08X}{}{}{};",
                             perspective ? "in perspective, writes no depth" : "no perspective", d.vs_hash, d.viewport->x, d.viewport->y,
                             d.viewport->width, d.viewport->height, d.depth_control, d.depth_test ? ", tests depth" : "", d.depth_write ? ", writes it" : "",
                             perspective               ? ""
                             : d.screen_space          ? ", in pixels"
                             : shader.flat             ? ", listed as flat"
                             : shader.place.first >= 0 ? fmt::format(", c{} has another view's matrix", shader.place.first)
                                                       : ", none found");
}
// Port 1973: where this draw's scene can have a pixel, with this draw: what TakeSceneLocked makes the scene's area of, one around it too.
Bounds::Rect ReachOf(const Frame &now, const SceneDraw &d) {
  Bounds in;
  for (uint32_t i = 0; i < std::min(now.wrote_count, uint32_t(now.wrote.size())); ++i)
    if (now.wrote[i].depth == d.depth && now.wrote[i].image == d.depth->generation && !now.wrote[i].cleared)
      in = now.wrote[i].in;
  in.Add(d.viewport->x, d.viewport->y, d.viewport->width, d.viewport->height);
  in.x0 -= 1.0f, in.y0 -= 1.0f, in.x1 += 1.0f, in.y1 += 1.0f;
  return in.Inside(d.depth->scale.Size(d.depth->width), d.depth->scale.Size(d.depth->height));
}
// A frame has at most kTracks of them: the vectors of one are not another's.
uint64_t SerialOf(uint64_t frame, uint32_t track) { return frame * kTracks + track; }

// Port 1976: whether this draw is of the pass the picture will be made of, as the last frame's was; its first draw says how the things' motion is got.
void NoteMarks(Track &t, const SceneDraw &d, uint64_t frame) {
  Marks &m = g_marks;
  const uint32_t pass = t.passes.Of(d.depth->generation);
  if (!g_use.marks || pass != t.scene_pass || !ObjectsOn())
    return;
  const bool first = m.serial != g_serial;
  if (first) {
    const float cleared_to = g_picture.clears.DepthOf(d.depth, d.depth->generation, g_picture.scenes);
    m = Marks{};
    m.serial = g_serial;
    m.image = d.depth->generation;
    m.pass = pass;
    m.track = uint32_t(&t - g_tracks.data());
    m.cleared_to = cleared_to;
    m.way = cleared_to < 0.0f || !BeforeCounts(t, frame) ? MarksTrial::Way::kDraws
            : g_use.marks_and_draws || g_use.marks_out   ? MarksTrial::Way::kBoth
            : t.marks.shared && !g_use.counts            ? MarksTrial::Way::kDraws  // (they would be lost)
                                                         : t.marks.At(frame);
    m.shared = t.marks.shared && g_use.counts;
    g_same.Begin();
  }
  m.now = (first || m.way != MarksTrial::Way::kDraws) && m.pass == pass;  // (the first one also hears what became of the marks before)
}

bool SetJitter(float x, float y) {
  if (g_jitter_x == x && g_jitter_y == y)
    return false;
  g_jitter_x = x;
  g_jitter_y = y;
  return true;
}

}  // namespace

bool NoteDrawLocked(const SceneDraw &d) {
  const uint64_t frame = TextureFrameLocked();
  Picture &picture = g_picture;
  if (picture.number != frame)
    BeginPicture(frame);
  g_moves = g_marks.now = false;
  g_move_as = 0;
  g_move_shares = false;
  if (d.depth && !d.screen_space) {
    ++picture.drawn;
    if (d.viewport)
      picture.drawn_in.Add(d.viewport->x, d.viewport->y, d.viewport->width, d.viewport->height);
  }
  if (d.depth && d.depth_write)
    picture.clears.Use(d.depth, picture.scenes);
  Track *track = d.depth && d.viewport && d.reg ? TrackLocked() : nullptr;
  if (!track)
    return SetJitter(0.0f, 0.0f);
  Track &t = *track;
  Frame &now = t.now;
  if (now.number != frame)
    BeginFrame(t, frame);
  g_serial = SerialOf(frame, uint32_t(track - g_tracks.data()));
  const std::array<float, 4> rect{d.viewport->x, d.viewport->y, d.viewport->width, d.viewport->height};
  bool whole = false, own_view = false;
  if (g_use.every) {
    for (uint32_t i = 0; i < t.seen_count && !whole; ++i)
      if (t.seen[i].rect == rect)
        whole = true, own_view = !t.seen[i].part;
  } else {
    whole = t.scene_view == rect;
  }
  Shader &shader = ShaderOf(d.vs_hash);
  float m[16];
  Form form = Form::kColumns;
  Perspective p;
  const bool perspective = !d.screen_space && !shader.flat && MatrixOf(d, shader, m, form, p);
  const bool over = g_use.every && picture.scenes != g_turn.turn;  // (port 1867)
  if (over)
    NoteOver(now, d, shader, perspective);
  if (d.depth == t.scene)  // port 1976
    NoteMarks(t, d, frame);
  Group *group = nullptr;
  if (perspective) {
    for (uint32_t i = now.group_count; i-- > 0 && !group;)
      if (now.groups[i].depth == d.depth)
        group = &now.groups[i];
    // (another image, or all of it cleared: another pass)
    if (group && !group->pass.Goes(d.depth->generation))
      group = nullptr;
    if (!group && now.group_count < kMaxGroups) {
      group = &now.groups[now.group_count++];
      *group = Group{};
      group->depth = d.depth;
      group->pass.image = d.depth->generation;
      group->cleared_to = picture.clears.DepthOf(d.depth, d.depth->generation, picture.scenes);
      group->pass_number = d.depth == t.scene ? t.passes.number : 0;
    }
    if (group) {
      const plume::RenderViewport &v = *d.viewport;
      const uint32_t view = group->views.Add({v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth}, p);
      if (view != Views::kNone && now.draws.size() < kMaxDraws) {
        Kept k;
        k.key = (d.range ^ d.vs_hash * 0x9E3779B97F4A7C15ull) * 0xC2B2AE3D27D4EB4Full ^ d.mesh;
        k.mesh = d.mesh;
        std::memcpy(k.m, m, sizeof(m));
        k.form = form;
        k.group = uint8_t(group - now.groups);
        k.view = uint8_t(view);
        k.world = shader.world;
        TakeBone(d, shader, k);
        if (t.moving.count && d.depth == t.scene && whole) {
          if (const uint32_t at = t.moving.Next(k.key); at < t.before.draws.size()) {
            const Kept &b = t.before.draws[at];
            const Window window = g_use.every ? WindowOf({v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth}, t.before.size[0], t.before.size[1])
                                              : t.scene_window;
            const Mat4 was = FromRegisters(b.m, b.form), is = FromRegisters(k.m, k.form);
            // (a number's rows have the jitter in them: one that is not shifted, below, has its own)
            g_move_shares = g_marks.now && g_marks.way != MarksTrial::Way::kDraws && g_use.together && !d.rectangles && (d.depth_write || !(over || own_view));
            if (g_move_shares && g_same.count)
              g_move_as = g_same.Find(is, was, NearPlaneOf(p), v.width, v.height);
            // (alone, the number is all that is asked for)
            g_moves = (g_move_as && g_marks.way == MarksTrial::Way::kMarks) || MotionRows(was, is, window, g_move_rows, g_move_shares ? &g_move_clip : nullptr);
            g_move_in = g_moves && over ? ReachOf(now, d) : Bounds::Rect{};
            g_numbers.moving += g_moves;
          }
        }
        now.draws.push_back(k);
      }
    }
  }
  if (now.jitter[0] == 0.0f && now.jitter[1] == 0.0f)
    return SetJitter(0.0f, 0.0f);
  DrawFacts f;
  f.scene_target = d.depth == t.scene;
  f.screen_space = d.screen_space;
  f.rectangles = d.rectangles;
  f.whole_viewport = whole;
  f.perspective = perspective;
  f.flat = shader.flat;
  f.depth_test = d.depth_test;
  f.depth_write = d.depth_write;
  f.over = over || own_view;
  if (!TakesJitter(f))
    return SetJitter(0.0f, 0.0f);
  ++g_numbers.jittered;
  return SetJitter(now.jitter[0], now.jitter[1]);
}

namespace {
// The passes of the scene the draws belong to now.
Frame *PassesLocked() {
  Track *t = g_picture.number == TextureFrameLocked() ? TrackLocked() : nullptr;
  return t && t->now.number == g_picture.number ? &t->now : nullptr;
}
}  // namespace

void NoteClearedLocked(const HostSurface *surface) {
  const uint64_t frame = TextureFrameLocked();
  if (g_picture.number != frame)
    BeginPicture(frame);
  g_picture.clears.Add(surface, surface->generation, surface->clear_depth);
  if (Frame *now = PassesLocked()) {
    if (Track &t = *TrackLocked(); t.scene == surface)
      t.passes.Cleared(surface->generation);  // port 1976
    for (uint32_t i = 0; i < now->group_count; ++i)
      if (now->groups[i].depth == surface)
        now->groups[i].pass.Cleared(surface->generation);
    for (uint32_t i = 0; i < std::min(now->wrote_count, uint32_t(now->wrote.size())); ++i)
      if (now->wrote[i].depth == surface && now->wrote[i].image == surface->generation)
        now->wrote[i].cleared = true;
  }
}

void NoteTakenLocked(const HostSurface *surface, const std::shared_ptr<DepthImage> &image, uint32_t texture) {
  Frame *now = PassesLocked();
  for (uint32_t i = 0; now && i < now->group_count; ++i) {
    Group &g = now->groups[i];
    if (g.depth != surface || g.pass.image != surface->generation)
      continue;
    g.pass.Taken(surface->generation);
    g.taken = image;
    g.taken_by = texture;
  }
}

namespace {

// Where a pass's depth is, and the image when it is no more in the target's.
DepthPlace PlaceOf(const Group &g, std::shared_ptr<DepthImage> &image) {
  image = g.taken.lock();
  if (image && !image->texture)
    image.reset();
  const DepthPlace place = DepthPlaceOf(g.pass, g.depth->generation, image ? image->generation : 0);
  if (place != DepthPlace::kTaken)
    image.reset();
  return place;
}

// The frame's passes in words: which depth targets, how many draws, and what became of their depth before the upscale.
std::string PassesText(const Frame &now, uint32_t render_width, uint32_t render_height) {
  std::string text = fmt::format("the picture {}x{};", render_width, render_height);
  for (uint32_t i = 0; i < now.group_count; ++i) {
    const Group &g = now.groups[i];
    if (!SurfaceAliveLocked(g.depth)) {
      text += fmt::format(" [{}] a target that is gone, {} draws;", i, g.views.total);
      continue;
    }
    const HostSurface &d = *g.depth;
    std::shared_ptr<DepthImage> image;
    const DepthPlace place = d.texture ? PlaceOf(g, image) : DepthPlace::kGone;
    text += fmt::format(" [{}] {:08X} {}x{}{}: {} draws in perspective in {} views", i, d.guest_va, d.scale.Size(d.width),
                        d.scale.Size(d.height), d.samples == plume::RenderSampleCount::COUNT_1 ? "" : " multisampled", g.views.total,
                        g.views.count);
    for (uint32_t v = 0; v < g.views.count && v < 3; ++v) {
      const auto &r = g.views.views[v];
      text += fmt::format("{}{} at {:.0f},{:.0f} {:.0f}x{:.0f}", v ? ", " : " (", r.draws, r.rect[0], r.rect[1], r.rect[2], r.rect[3]);
    }
    text += ")";
    text += place == DepthPlace::kTarget    ? ", depth in the target"
            : place == DepthPlace::kTaken   ? ", depth in the image a texture took at a whole clear"
            : place == DepthPlace::kCleared ? ", cleared whole since, no texture took it"
                                            : ", the target has another image and none that is known has its depth";
    if (g.taken_by)
      text += fmt::format(" (taken by {:08X}{})", g.taken_by, g.pass.cleared ? ", cleared before that" : "");
    text += ";";
  }
  return text;
}

}  // namespace

Scene TakeSceneLocked(const HostSurface *color, uint32_t render_width, uint32_t render_height, uint32_t output_width,
                      uint32_t output_height, bool steps) {
  Scene scene;
  const double start = SecondsNow();
  SetJitter(0.0f, 0.0f);
  const uint64_t frame = TextureFrameLocked();
  Picture &picture = g_picture;
  if (picture.number != frame)
    BeginPicture(frame);  // (no draw noted: chosen just now, or a frame of rectangles)
  // More than one upscale in a frame: one scene has the history, the others the fallback's upscale; or each its own (port 1867).
  Track *track = TrackLocked();
  const bool every = g_use.every;
  const uint32_t turn = picture.scenes++, drawn = std::exchange(picture.drawn, 0);
  const Bounds::Rect drawn_in = std::exchange(picture.drawn_in, Bounds{}).Inside(render_width, render_height);
  uint32_t &counted = picture.scene_draws[std::min(turn, SceneTurn::kScenes - 1)];
  counted = std::max(counted, drawn);  // (of those past the last place the one with the most: many small ones are no main scene)
  const auto other = [&](const char *why) {
    ++g_numbers.others;
    g_numbers.others_draws += drawn;
    g_numbers.others_in = drawn_in;
    scene.area = drawn_in;
    scene.why = why;
    scene.other = true;
    return scene;
  };
  if (!track)
    return other(every ? "a scene whose draws were not looked at yet" : "not the frame's main scene");
  Track &t = *track;
  Frame &now = t.now;
  if (now.number != frame)
    BeginFrame(t, frame);  // (none of its draws was one with a depth target)
  scene.over = every && turn != g_turn.turn;
  scene.track = uint32_t(track - g_tracks.data());
  scene.serial = SerialOf(frame, scene.track);
  g_took = track;
  now.taken = true;
  if (g_passes_due) {
    g_passes += fmt::format("{}scene {}: {}{}", g_passes.empty() ? "" : " | ", turn + 1, PassesText(now, render_width, render_height), g_unshifted);
    g_unshifted.clear();
    g_unshifted_count = 0;
    g_passes_due = turn + 1 < picture.looked;
  }
  const auto no = [&](const char *why) {
    now.taken = false;  // (a picture that is no scene does not stand in the way of the frame's next)
    if (scene.over) {
      g_numbers.over_why = why;
      return other(why);
    }
    scene.why = why;
    g_numbers.why = why;
    return scene;
  };
  // The scene: the depth target of the picture's size most of the draws in perspective went to.
  Group *best = nullptr;
  uint32_t live_but_other_size = 0;
  for (uint32_t i = 0; i < now.group_count; ++i) {
    Group &g = now.groups[i];
    if (!SurfaceAliveLocked(g.depth) || !g.depth->texture || !g.depth->depth)
      continue;
    if (g.depth->scale.Size(g.depth->width) < render_width || g.depth->scale.Size(g.depth->height) < render_height ||
        !(g.depth->scale == color->scale)) {
      live_but_other_size += g.views.total;
      continue;
    }
    // (over another scene the last that is still there: what was drawn before its depth was cleared is not in it)
    std::shared_ptr<DepthImage> gone;
    if (scene.over && best && g.views.total <= best->views.total && PlaceOf(*best, gone) != DepthPlace::kCleared && PlaceOf(*best, gone) != DepthPlace::kGone)
      continue;
    if (!best || scene.over || g.views.total > best->views.total)
      best = &g;
  }
  // (a portrait can be one draw; a frame's main scene is none with so few)
  if (!best || best->views.total < (scene.over ? 1u : 4u))
    return no(live_but_other_size >= 4 ? "no depth target of the picture's size" : "no draws in perspective");
  const HostSurface &depth = *best->depth;
  if (depth.samples != plume::RenderSampleCount::COUNT_1)
    return no("the scene's depth is multisampled (msaa_level above 1)");
  // Its depth: in the target, or, resolved and cleared before the upscale (Beautiful Katamari), in the image the texture took.
  std::shared_ptr<DepthImage> image;
  switch (PlaceOf(*best, image)) {
    case DepthPlace::kTarget:
      break;
    case DepthPlace::kTaken:
      if (!REXCVAR_GET(renut_fsr3_taken_depth))
        return no("the scene's depth went to the texture it was resolved to (renut_fsr3_taken_depth is off)");
      if (image->samples != plume::RenderSampleCount::COUNT_1 || image->host_width != depth.scale.Size(depth.width) ||
          image->host_height != depth.scale.Size(depth.height))
        return no("the scene's depth went to a texture in another form");
      break;
    case DepthPlace::kCleared:
      return no("the scene's depth was cleared before the upscale");
    case DepthPlace::kGone:
      return no("the scene's depth target got another image before the upscale");
  }
  if (!every && best->views.Split())
    return no("more than one view in the picture");
  const uint32_t group = uint32_t(best - now.groups);
  std::array<uint8_t, kMostParts> parts{uint8_t(best->views.Main())};
  const uint32_t part_count = every ? PartsOf(best->views, parts) : 1;
  std::array<Window, kMostParts> windows;
  bool understood = part_count != 0;
  double covered = 0.0;
  for (uint32_t i = 0; i < part_count; ++i) {
    const Views::View &view = best->views.views[parts[i]];
    const Window &window = windows[i] = WindowOf(view.rect, render_width, render_height);
    Scene::Part &part = scene.parts[i];
    part.terms = DepthTermsOf(view.projection, window, Text().metre);
    part.right = int32_t(render_width), part.bottom = int32_t(render_height);
    if (part_count > 1) {
      Bounds in;
      in.Add(view.rect[0], view.rect[1], view.rect[2], view.rect[3]);
      const Bounds::Rect r = in.Inside(render_width, render_height);
      part.left = r.left, part.top = r.top, part.right = r.right, part.bottom = r.bottom;
      understood &= !r.Empty();
    }
    covered += window.w * window.h;
    understood &= part.terms.ok && part.terms.y > 0.0f == scene.parts[0].terms.y > 0.0f &&
                  (scene.over         ? view.rect[2] >= 32.0f && view.rect[3] >= 32.0f
                   : part_count > 1 ? window.w > 0.2 && window.h > 0.2
                                    : window.w > 0.5 && window.h > 0.5);
  }
  if (!understood || (part_count > 1 && !scene.over && !(covered > 0.4)))
    return no("the scene's projection or viewport is none this understands");
  scene.part_count = part_count;
  scene.terms = scene.parts[0].terms;
  if (scene.over && !ClearedFar(best->cleared_to, scene.terms.y > 0.0f))
    return no("a scene over another whose depth was not cleared whole before it");
  if (scene.over) {
    scene.far_depth = best->cleared_to;
    scene.area = {0, 0, int32_t(render_width), int32_t(render_height)};
    for (uint32_t i = 0; now.wrote_count <= now.wrote.size() && i < now.wrote_count; ++i)
      if (now.wrote[i].depth == best->depth && now.wrote[i].image == best->pass.image && (!now.wrote[i].cleared || best->pass.taken)) {
        Bounds in = now.wrote[i].in;  // (and one around: what the pass takes for the scene's)
        in.x0 -= 1.0f, in.y0 -= 1.0f, in.x1 += 1.0f, in.y1 += 1.0f;
        scene.area = in.Inside(render_width, render_height);
      }
    if (scene.area.Empty())
      return no("a scene over another that wrote no depth");
  }

  const uint32_t size[4] = {render_width, render_height, output_width, output_height};
  const bool same_sizes = SizesGoOn(size, t.before.size, steps, t.before.fresh);  // port 1345
  const bool stepped = size[0] != t.before.size[0] || size[1] != t.before.size[1];
  std::copy(std::begin(size), std::end(size), now.size);

  // Port 1344: which of the draws moved by themselves, for the next frame: the last ones first, some frames longer.
  static std::vector<std::pair<uint64_t, uint8_t>> resting;
  resting.clear();
  for (uint32_t i = 0; i < t.moving.count; ++i)
    if (t.moving.keys[i].age < kRestFrames)
      resting.emplace_back(t.moving.keys[i].key, uint8_t(t.moving.keys[i].age + 1));
  t.moving.Clear();
  t.moving_frame = frame;
  const bool objects = ObjectsOn();
  bool moving = false;  // some of the draws' motions could be told from the camera's

  // The scene's draws, part by part, and those met in the frame before too.
  static std::vector<Pair> pairs;
  static std::vector<uint64_t> keys[2];
  static std::vector<uint32_t> index[2], table;
  static std::vector<std::pair<uint32_t, uint32_t>> met;
  const auto collect = [](const Frame &f, uint32_t g, uint32_t v, uint32_t side) {
    keys[side].clear();
    index[side].clear();
    for (uint32_t i = 0; i < f.draws.size(); ++i)
      if (f.draws[i].group == g && f.draws[i].view == v) {
        keys[side].push_back(f.draws[i].key);
        index[side].push_back(i);
      }
  };
  bool all_fresh = true;
  uint32_t draws = 0;
  for (uint32_t at = 0; at < part_count; ++at) {
    Scene::Part &part = scene.parts[at];
    const Window &window = windows[at];
    FrameFacts facts;
    facts.ran_before = BeforeCounts(t, frame) && (part_count == 1 ? t.before.part_count == 1
                                                                  : t.before.part_count == part_count && SamePlace(window, t.before.windows[at]));
    facts.same_sizes = same_sizes;
    collect(now, group, parts[at], 0);
    facts.draws = uint32_t(keys[0].size());
    draws += facts.draws;
    pairs.clear();
    met.clear();
    if (facts.ran_before) {
      collect(t.before, t.before.group, t.before.parts[at], 1);
      MatchKeys(keys[0], keys[1], table, met);
      facts.matched = uint32_t(met.size());
      // Spread over the frame; every draw known to stand still among them.
      const size_t step = std::max<size_t>(1, (met.size() + kMaxPairs - 1) / kMaxPairs);
      for (size_t i = 0; i < met.size(); ++i) {
        const Kept &a = now.draws[index[0][met[i].first]], &b = t.before.draws[index[1][met[i].second]];
        if (i % step && !(a.world && pairs.size() < 2 * kMaxPairs))
          continue;
        Pair p;
        p.now = FromRegisters(a.m, a.form);
        p.before = FromRegisters(b.m, b.form);
        p.mesh = a.mesh;
        p.world = a.world;
        pairs.push_back(p);
      }
    }
    Camera camera = REXCVAR_GET(renut_fsr3_camera_motion) ? CameraMotion(pairs, window, part.terms, render_width, render_height) : Camera{};
    // (of a few draws nothing may be found: over another scene the camera stands then, and what moves has its own motion. Drawn shifted and not
    // smoothed it would shake)
    facts.camera = camera.ok || scene.over || !REXCVAR_GET(renut_fsr3_camera_motion);
    const Numbers::Found found{camera.agree, camera.groups, camera.score, camera.second};
    if (!camera.ok) {
      camera = Camera{};
      StillRows(camera.rows);
      for (int i = 0; i < 4; ++i)
        camera.clip[i][i] = 1.0;
      camera.ok = scene.over;
    }
    std::copy(std::begin(camera.rows), std::end(camera.rows), part.rows);
    part.fresh = StartAnew(facts);
    all_fresh &= part.fresh;
    const auto middle = MotionAt(part.rows, window.x + 0.5 * window.w, window.y + 0.5 * window.h, part.terms.x + part.terms.y / 100.0f);
    part.motion = float(std::sqrt(middle[0] * middle[0] * render_width * render_width + middle[1] * middle[1] * render_height * render_height));
    if (!scene.over) {
      g_numbers.draws += facts.draws;
      g_numbers.matched += facts.matched;
      g_numbers.agree += found.agree;
      g_numbers.groups += found.groups;
      g_numbers.score += found.score;
      g_numbers.second += found.second;
      g_numbers.motion += part.motion;
      ++g_numbers.parts;
    }
    if (!camera.ok || part.fresh || !objects)
      continue;
    moving = true;
    const Kept *a0 = nullptr, *b0 = nullptr;
    bool moved = false;
    // (one frame's in words, the first times: where on the picture, how far, how many draws)
    static uint32_t told = 0;
    const bool tell = !scene.over && !at && g_own.empty() && told < 6;
    const double least = std::max(0.0, double(REXCVAR_GET(renut_fsr3_objects_px)));
    uint32_t pieces = 0, things = 0;
    const auto tell_pieces = [&] {
      if (pieces)
        g_own += fmt::format(" x{};", pieces);
      pieces = 0;
    };
    for (const auto &[n, b] : met) {
      const Kept &a = now.draws[index[0][n]], &c = t.before.draws[index[1][b]];
      if (a.world)
        continue;
      // (the pieces of one thing come one after the other with one matrix)
      if (!a0 || a.form != a0->form || c.form != b0->form || std::memcmp(a.m, a0->m, sizeof(a.m)) || std::memcmp(c.m, b0->m, sizeof(c.m))) {
        const Mat4 here = FromRegisters(a.m, a.form), before = FromRegisters(c.m, c.form);
        moved = MovesByItself(here, before, camera, window, part.terms, render_width, render_height, least);
        if (tell) [[unlikely]] {
          tell_pieces();
          if (moved && ++things <= 24)
            g_own += fmt::format(" at {:.0f},{:.0f} {:.2f} px",
                                 (window.x + window.w * (0.5 + 0.5 * here[0][3] / here[3][3])) * render_width,
                                 (window.y + window.h * (0.5 - 0.5 * here[1][3] / here[3][3])) * render_height,
                                 OwnMotion(here, before, camera, window, part.terms, render_width, render_height, 1e9));
        }
      }
      a0 = &a, b0 = &c;
      if (moved) {
        t.moving.Add(a.key, 0);
        pieces += tell && things <= 24;
      }
    }
    if (tell) {
      tell_pieces();
      told += !g_own.empty();
      if (!g_own.empty())
        g_own += fmt::format(" {} things in all, and {} keys that moved in the last {} frames", things, resting.size(), kRestFrames);
    }
  }
  // (what lies in no part has its own motion, whether it moves or not)
  const auto part_of = [&](const Kept &k) { return std::find(parts.begin(), parts.begin() + part_count, k.view) != parts.begin() + part_count; };
  if (moving && every && best->views.count > part_count)
    for (const Kept &k : now.draws)
      if (k.group == group && !part_of(k))
        t.moving.Add(k.key, 0);
  if (moving) {
    for (const auto &[key, age] : resting)
      t.moving.Add(key, age);
    if (t.moving.count)
      for (uint32_t i = 0; i < now.draws.size(); ++i)
        if (const Kept &k = now.draws[i]; k.group == group && (every || k.view == parts[0]))
          if (MovingKeys::Key *key = t.moving.Find(k.key))
            key->draws.push_back(i);
  }
  scene.fresh = now.fresh = all_fresh;
  std::copy(std::begin(scene.parts[0].rows), std::end(scene.parts[0].rows), scene.rows);
  scene.motion = scene.parts[0].motion;
  g_numbers.steps += stepped && !scene.fresh;
  scene.depth = best->depth;
  scene.taken = std::move(image);
  // Port 1976: marked, if it is the pass that was taken for the scene's own.
  t.scene_pass = best->pass_number;
  if (g_marks.serial == scene.serial && g_marks.begun) {
    if (g_marks.pass == best->pass_number && g_marks.image == best->pass.image) {
      scene.marks = g_marks.way;
      ++(scene.marks == MarksTrial::Way::kMarks ? g_numbers.marked : g_numbers.marks_tried);
    } else
      t.marks.Lost(frame);
  }
  g_numbers.taken += scene.taken != nullptr;
  t.phases = scene.phases = JitterPhases(render_width, output_width);
  // (a scene in another target or viewport than the one the jitter was given to was drawn without it)
  const auto rect_of = [&](uint32_t view) {
    const auto &r = best->views.views[view].rect;
    return std::array<float, 4>{r[0], r[1], r[2], r[3]};
  };
  bool shifted = best->depth == t.scene;
  if (every)
    for (uint32_t i = 0; i < std::max(part_count, uint32_t(t.before.part_count)) && shifted; ++i)
      shifted = i < part_count && i < t.seen_count && t.seen[i].part && t.seen[i].rect == rect_of(parts[i]);
  else
    shifted = shifted && rect_of(parts[0]) == t.scene_view;
  if (shifted)
    std::copy(std::begin(now.jitter), std::end(now.jitter), scene.jitter);
  else
    now.jitter[0] = now.jitter[1] = 0.0f;
  // (port 1345: in this frame's pixels, when that one was of another size)
  for (int i = 0; i < 2; ++i)
    scene.jitter_before[i] = t.before.jitter[i] * (stepped && t.before.size[i] ? float(size[i]) / float(t.before.size[i]) : 1.0f);
  now.group = group;
  now.parts = parts;
  now.windows = windows;
  now.part_count = part_count;
  now.scene = best->depth;
  t.scene_window = windows[0];

  if (scene.over) {
    ++g_numbers.overs;
    g_numbers.overs_fresh += scene.fresh;
    g_numbers.overs_draws += draws;
    g_numbers.microseconds += (SecondsNow() - start) * 1e6;
    return scene;
  }
  g_numbers.fresh += scene.fresh;
  g_numbers.microseconds += (SecondsNow() - start) * 1e6;
  return scene;
}

void RanLocked() {
  Track &t = *g_took;
  t.now.ran = true;
  t.scene = t.now.scene;
  const Views &views = t.now.groups[t.now.group].views;
  std::copy_n(views.views[t.now.parts[0]].rect.begin(), 4, t.scene_view.begin());
  t.seen_count = 0;
  const auto see = [&](uint32_t view, bool part) {
    Track::Seen seen{{}, part};
    std::copy_n(views.views[view].rect.begin(), 4, seen.rect.begin());
    for (uint32_t i = 0; i < t.seen_count; ++i)
      if (t.seen[i].rect == seen.rect)
        return;
    t.seen[t.seen_count++] = seen;
  };
  for (uint32_t i = 0; i < t.now.part_count; ++i)
    see(t.now.parts[i], true);
  for (uint32_t i = 0; g_use.every && i < views.count; ++i)
    see(i, false);
  g_numbers.ran += !g_use.every || uint32_t(g_took - g_tracks.data()) == g_turn.turn;
}

bool LikelyLocked() {
  const uint64_t frame = TextureFrameLocked();
  const Track &t = g_tracks[0];  // (asked for the upscaler with one scene a frame)
  return g_live && BeforeCounts(t, frame) && t.now.number == frame && !t.now.taken && g_picture.scenes >= g_turn.turn;
}

namespace {
void ForgetLocked() {
  g_tracks = {};
  g_took = &g_tracks[0];
  g_picture = {};
  g_jitter_x = g_jitter_y = 0.0f;
  g_moves = false;
  g_marks = {};
  g_turn = SceneTurn{};
  g_passes.clear();
  g_unshifted.clear();
  g_unshifted_count = 0;
  g_passes_due = true;
}
}  // namespace

namespace {
std::string StencilDrawsText(const StencilDraws &s) {
  if (!s.draws)
    return "no draw of it tests the stencil";
  std::string to = fmt::format("{} of its draws test the stencil, {} that write depth ({} of them of things that move) come before them and {} ({}) after the first:", s.draws,
                               s.depths[0], s.moves[0], s.depths[1], s.moves[1]);
  for (uint32_t i = 0; i < std::min(s.draws, uint32_t(s.first.size())); ++i) {
    const StencilDraws::One &d = s.first[i];
    const std::string alpha = d.cover && d.alpha[0] <= d.alpha[1] ? fmt::format(" (alpha {} to {})", d.alpha[0], d.alpha[1]) : std::string();
    const std::string corners = d.cover && d.corners[0][3] != 0.0f
                                    ? fmt::format(" (corners {} {} {} {}, {} {} {} {})", d.corners[0][0], d.corners[0][1], d.corners[0][2], d.corners[0][3], d.corners[1][0],
                                                  d.corners[1][1], d.corners[1][2], d.corners[1][3])
                                    : std::string();
    to += fmt::format(" vs {:016X} ps {:016X} depth control {:08X} stencil {:06X} primitive {} of {} vertices, covers {}{}{}, {} depths behind it;", d.vs, d.ps, d.depth_control, d.words, d.primitive,
                      d.count, d.cover, alpha, corners, d.behind);
  }
  return to;
}
}  // namespace

void MarksSaidLocked(uint32_t track, uint32_t scenes, const char *why) {
  const uint64_t frame = TextureFrameLocked();
  Track &t = g_tracks[track];
  if (scenes)
    return t.marks.Kept(frame, scenes);
  const uint64_t before = t.marks.again;
  const bool shared = t.marks.shared;
  t.marks.Lost(frame, g_use.counts && g_stencil_draws[track].draws);
  if (t.marks.shared != shared)
    RGPU_INFO("[renut] {}: the marks of the things that move (renut_taa_marks) were lost in the frame's scene {}: {}. From here on they stand beside the game's "
              "counts (renut_taa_marks_shadows). The scene: {}", g_use.name, track + 1, why, StencilDrawsText(g_stencil_draws[track]));
  else if (t.marks.again != before)
    RGPU_INFO("[renut] {}: the marks of the things that move (renut_taa_marks) were lost in the frame's scene {}: {}. They are drawn once more for {} frames. The scene: {}", g_use.name,
              track + 1, why, t.marks.again - frame,
              StencilDrawsText(g_stencil_draws[track]));
}

void MarksNumbersLocked(uint32_t track, uint32_t numbers, uint32_t most, bool full) {
  Numbers &n = g_numbers;
  n.numbers += numbers, n.numbers_most = std::max(n.numbers_most, numbers), n.numbers_room = most, n.together += g_same.met;
  const uint64_t frame = TextureFrameLocked();
  // (not begun with so many that a few more would be too many: those go with the camera in the frame they are first too many in)
  MarksTrial &marks = g_tracks[track].marks;
  if ((full || (marks.kept < MarksTrial::kProof && numbers > most - most / 8)) && marks.Full(frame))
    RGPU_INFO("[renut] {}: too many things moved in the frame's scene {} for the numbers of their marks ({}{} of {}; renut_taa_marks): they are drawn once more for {} "
              "frames, and again whenever there are as many", g_use.name, track + 1, full ? "more than " : "", numbers, most, MarksTrial::kWait);
}

void SetUseLocked(const SceneUse &use) {
  const bool other = use.every != g_use.every;
  g_marks_and_draws = use.marks_and_draws;
  g_marks_out = use.marks_out;
  g_use = use;
  if (other)
    ForgetLocked();  // (the records are another kind's)
}

void SetLiveLocked(bool live) {
  if (g_live == live)
    return;
  g_live = live;
  SteadyOffLocked();  // port 1600
  ForgetLocked();
}

namespace {

void Report(int seconds) {
  const Numbers n = g_numbers;
  g_numbers = Numbers{};
  const double f = n.ran ? 1.0 / n.ran : 0.0;
  const uint32_t scenes = n.marked + n.marks_tried;
  const std::string numbers = scenes ? fmt::format("; {:.1f} numbers a scene, {} of {} at most, {:.1f} draws with an earlier thing's", double(n.numbers) / scenes, n.numbers_most,
                                                   n.numbers_room, double(n.together) / scenes) : std::string();
  RGPU_INFO("[renut] {} ({} s): {} of {} frames, {} without history; a frame: {:.1f} scene draws, {:.1f} met the frame "
            "before, {:.1f} jittered; the camera out of {:.1f} motions, {:.1f} draws agree (score {:.1f}, the next {:.1f}), "
            "{:.2f} px at the middle; {:.1f} draws with a motion of their own ({} scenes with their marks alone, {} with both{}); {} steps of the size; {} with the depth from the "
            "texture that took it; {:.1f} views with a camera; {:.0f} us of the render thread; {} other scenes with the fallback ({:.1f} draws each, at {},{} "
            "{}x{}, the main one is number {} of the frame){}{}; {} scenes over it with a history of their own ({} without, {:.1f} draws each){}{}",
            g_use.name, seconds, n.ran, n.frames, n.fresh, n.draws * f, n.matched * f, n.jittered * f, n.groups * f, n.agree * f, n.score * f,
            n.second * f, n.motion * f, n.moving * f, n.marked, n.marks_tried, numbers, n.steps, n.taken, n.parts * f, n.microseconds * f, n.others,
            n.others ? double(n.others_draws) / n.others : 0.0, n.others_in.left, n.others_in.top, n.others_in.right - n.others_in.left,
            n.others_in.bottom - n.others_in.top, g_turn.turn + 1, n.why ? "; last refusal: " : "", n.why ? n.why : "", n.overs,
            n.overs_fresh, n.overs ? double(n.overs_draws) / n.overs : 0.0, n.over_why ? "; one refused: " : "", n.over_why ? n.over_why : "");
  // (what a refusal is about; and once it runs, the first times, what it runs on)
  static uint32_t told = 0;
  if (!g_passes.empty() && (n.why || n.over_why || told < 3)) {
    ++told;
    RGPU_INFO("[renut] {}: a frame's passes at the composite: {}", g_use.name, g_passes);
  }
  g_passes.clear();
  g_passes_due = true;
  static uint32_t own_told = 0;
  if (!g_own.empty() && own_told < 6) {
    ++own_told;
    RGPU_INFO("[renut] {}: one frame's draws that moved by themselves (their origin on the {}x{} picture, how far):{}",
              g_use.name, g_tracks[g_use.every ? g_turn.turn : 0].before.size[0], g_tracks[g_use.every ? g_turn.turn : 0].before.size[1], g_own);
    g_own.clear();
  }
}

}  // namespace

}  // namespace renut::gpu::fsr3
