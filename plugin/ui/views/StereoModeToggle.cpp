#include "StereoModeToggle.h"

#include "core/CustomIcons.h"
#include "core/Help.h"
#include "core/Icons.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Clickable.h"

namespace t3k::ui {

namespace {
// The 36px highlight snaps to the selected side, inset 4px from the outer
// edge; each segment is highlight-width so its icon centres under it.
constexpr int kOuterInset = 4;
constexpr int kHighlightWidth = 36;
constexpr int kHighlightHeight = 28;
constexpr int kGlyph = 12;
constexpr auto kParallelIcon =
    R"svg(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 20 12" fill="none" stroke="#ffffff" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"><path d="M1 6h18M4 6V1h12v5M4 6v5h12V6"/></svg>)svg";
}  // namespace

class StereoModeToggle::Segment : public Clickable {
public:
  Segment(const char* svg, float glyphWidth, help::Key helpKey)
      : Clickable({}), svg_(svg), glyphWidth_(glyphWidth) {
    setHelpText(help::text(helpKey));
    setTitle(helpKey == help::Key::monoMode     ? "Mono"
             : helpKey == help::Key::stereoMode ? "Stereo"
                                                : "Parallel");
    setToggleable(true);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
  }

  void setSelected(bool selected) {
    selected_ = selected;
    setToggleState(selected, juce::dontSendNotification);
    repaint();
  }

  void paintButton(juce::Graphics& g, bool, bool) override {
    const auto glyph = juce::Rectangle<float>(glyphWidth_, static_cast<float>(kGlyph))
                           .withCentre(getLocalBounds().toFloat().getCentre());
    Icons::draw(g, svg_, glyph, selected_ ? theme::kWhite : theme::kGray);
  }

private:
  const char* svg_;
  float glyphWidth_;
  bool selected_ = false;
};

StereoModeToggle::StereoModeToggle()
    : mono_(std::make_unique<Segment>(custom_icons::kCircleBold, kGlyph, help::Key::monoMode)),
      stereo_(std::make_unique<Segment>(custom_icons::kStereoCircles,
                                        kGlyph + kGlyph * 0.45f,
                                        help::Key::stereoMode)),
      parallel_(std::make_unique<Segment>(kParallelIcon, 20, help::Key::parallelMode)) {
  auto addMode = [this](Segment& segment, ChainMode mode) {
    segment.onClick = [this, mode, &segment] {
      if (onToggle) {
        onToggle(mode);
      }
      help::announce(segment.getTitle() + " selected");
    };
    addAndMakeVisible(segment);
  };
  addMode(*mono_, ChainMode::Mono);
  addMode(*stereo_, ChainMode::Stereo);
  addMode(*parallel_, ChainMode::Parallel);
  setMode(ChainMode::Mono);
  setSize(kWidth, kHeight);
}

StereoModeToggle::~StereoModeToggle() = default;

void StereoModeToggle::setMode(ChainMode mode) {
  mode_ = mode;
  mono_->setSelected(mode == ChainMode::Mono);
  stereo_->setSelected(mode == ChainMode::Stereo);
  parallel_->setSelected(mode == ChainMode::Parallel);
  repaint();
}

void StereoModeToggle::paint(juce::Graphics& g) {
  const auto box = getLocalBounds().toFloat();
  paint::fill(g, box, kHeight / 2.0f, theme::kSurfaceRaised);
  const float x = kOuterInset + static_cast<float>(mode_) * kHighlightWidth;
  paint::fill(g, {x, 4.0f, static_cast<float>(kHighlightWidth), static_cast<float>(kHighlightHeight)},
              kHighlightHeight / 2.0f, theme::kHighlight);
}

void StereoModeToggle::resized() {
  mono_->setBounds(kOuterInset, 0, kHighlightWidth, kHeight);
  parallel_->setBounds(kOuterInset + 2 * kHighlightWidth, 0, kHighlightWidth, kHeight);
  stereo_->setBounds(kOuterInset + kHighlightWidth, 0, kHighlightWidth, kHeight);
}

}  // namespace t3k::ui
