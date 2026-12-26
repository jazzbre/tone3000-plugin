#pragma once

#include <string>

enum class ChainMode { Mono, Stereo, Parallel };

struct ParallelMix {
  float gain = 1.0f;
  bool mute = false;
  bool solo = false;
  bool invert = false;
  float pan = 0.5f;
};

struct ParallelEdit {
  enum Action { Add, Duplicate, Remove, Gain, Pan, Mute, Solo, Invert, Limiter, Move };
  static constexpr int head = -1;
  static constexpr int tail = -2;
  Action action;
  int lane = 0;
  float value = 0;
  std::string blockId{};
  int position = 0;

  bool continuous() const { return action == Gain || action == Pan; }
};
