#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include "../../include/ChainMode.h"

namespace t3k::ui {

class StereoModeToggle : public juce::Component {
public:
  static constexpr int kWidth = 116;
  static constexpr int kHeight = 36;

  StereoModeToggle();
  ~StereoModeToggle() override;

  void setMode(ChainMode mode);
  std::function<void(ChainMode mode)> onToggle;

  void paint(juce::Graphics& g) override;
  void resized() override;

private:
  class Segment;
  std::unique_ptr<Segment> mono_, stereo_, parallel_;
  ChainMode mode_ = ChainMode::Mono;
};

}  // namespace t3k::ui
