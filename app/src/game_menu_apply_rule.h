// Port 1980 (2026-12-28): when a
// choice of a heavy row (a resolution, MSAA: the render targets are made anew) is taken while the menu is open. A press on its own at once; of
// several close together (a held direction goes through the choices, twenty a second) the first, and then the last, once they have rested: the
// ones passed by would each make a set of targets, tens of MB, for a few frames.
#pragma once

namespace blur {

class HeavyChoices {
 public:
  static constexpr double kRestS = 0.3;  // (longer than ImGui waits before a held button repeats: 0.275 s, then every 0.05 s)
  // A press at `now` (seconds). True: take the choice now.
  bool Press(double now) {
    const bool alone = !waiting_ && !(now - last_ < kRestS);
    waiting_ = !alone;
    last_ = now;
    return alone;
  }
  // Every frame. True: the choices that wait are to be taken now.
  bool Due(double now) {
    if (!waiting_ || now - last_ < kRestS)
      return false;
    waiting_ = false;
    last_ = now;
    return true;
  }
  bool waiting() const { return waiting_; }
  // The menu closes: what waits is taken there.
  void Forget() { waiting_ = false; }

 private:
  double last_ = -1e9;
  bool waiting_ = false;
};

}  // namespace blur
