#include "ChainView.h"

#include <algorithm>
#include <cmath>

#include "GalleryGeometry.h"
#include "core/Fonts.h"
#include "core/Help.h"
#include "core/Paint.h"
#include "core/Theme.h"
#include "widgets/Knob.h"
#include "widgets/Popover.h"
#include "widgets/ChromeTextButton.h"
#include "widgets/SegmentedText.h"

namespace t3k::ui {

namespace {
constexpr int kTitleSize = 16;

template <typename T>
void arrayMove(std::vector<T>& v, int from, int to) {
  if (from == to || from < 0 || to < 0 || from >= static_cast<int>(v.size()) ||
      to >= static_cast<int>(v.size()))
    return;
  T item = std::move(v[static_cast<size_t>(from)]);
  v.erase(v.begin() + from);
  v.insert(v.begin() + to, std::move(item));
}

std::vector<std::string> idsOf(const std::vector<ChainItem>& items) {
  std::vector<std::string> ids;
  ids.reserve(items.size());
  for (const auto& item : items) ids.push_back(item.blockId);
  return ids;
}
}  // namespace

// The tile travelling with the pointer: a snapshot of the tile at the drag
// ghost opacity, on the overlay layer so it rides above both lanes.
class ChainView::Ghost : public juce::Component {
public:
  explicit Ghost(juce::Image image) : image_(std::move(image)) {
    setInterceptsMouseClicks(false, false);
    setAlpha(gallery::kDragGhostOpacity);
    setSize(image_.getWidth(), image_.getHeight());
  }
  void paint(juce::Graphics& g) override { g.drawImageAt(image_, 0, 0); }

private:
  juce::Image image_;
};

// The lanes column inside the scroller: the lanes, and the rails that meet
// at the branch and merge points, drawn with the same lines as the lane
// rails. On a single row (mono) the rows coincide and a point is a straight
// rail.
class ChainView::Column : public juce::Component {
public:
  std::array<const Junction*, 2> points{};
  float topRow = 0, bottomRow = 0;  // the rows' centre y

  void paint(juce::Graphics& g) override {
    const float w = gallery::kLineWidth;
    const auto rail = [&](int a, int b, float y) {
      g.fillRect(juce::Rectangle<float>(static_cast<float>(std::min(a, b)), y - w / 2,
                                        static_cast<float>(std::abs(b - a)), w));
    };
    g.setColour(theme::kWhite);
    for (const auto* point : points) {
      if (point == nullptr || !point->x) continue;
      const int x = *point->x;
      rail(point->sharedEdge, x, (topRow + bottomRow) / 2);
      rail(x, point->leftEdge, topRow);
      rail(x, point->rightEdge, bottomRow);
      g.fillRect(juce::Rectangle<float>(x - w / 2, topRow - w / 2, w, bottomRow - topRow + w));
    }
  }
};

class ChainView::ParallelBoard : public juce::Component, public TileDragHost {
  using Edit = ParallelEdit;
  static constexpr int railWidth = 164;
  static constexpr int gap = 16;

  struct Row : juce::Component {
    GalleryLane lane;
    juce::Slider gain;
    static Knob::Options panOptions() {
      static const auto scale = [] {
        auto result = scales::linear(-100, 100, {}, 0);
        result.format = [](double value) { return scales::pan(value < 0.5).format(value); };
        return result;
      }();
      Knob::Options options;
      options.label = "Pan";
      options.size = 28;
      options.thumb = Knob::Thumb::secondary;
      options.variant = Knob::Variant::bipolar;
      options.scale = &scale;
      options.defaultValue = 0.5f;
      options.doubleClickResets = true;
      return options;
    }
    Knob pan{panOptions()};
    SegmentedText buttons{
        {{"M", "Mute this lane.", nullptr, 0},
         {"S", "Solo this lane.", nullptr, 0},
         {juce::String::fromUTF8("\xC3\x98"), "Invert lane polarity.", nullptr, 0}},
        SegmentedText::armed()};
    ChromeIconButton copy{Icon::Copy, ChromeIconButton::Tone::plain, help::Key::copyBlock};
    ChromeIconButton remove{Icon::Trash2, ChromeIconButton::Tone::plain, help::Key::removeBlock};
    int number;
    int offset = 0;
    std::vector<ChainItem> items;

    Row(ParallelBoard& board, int index)
        : lane(board.owner_.services_, ChainSide::left), number(index) {
      board.wire(lane);
      lane.setTitle("Lane " + juce::String(index + 1));
      lane.onPaste = [&board, this](int slot) {
        board.owner_.services_.chain.pasteBlock(ChainSide::left, offset + slot);
      };
      addAndMakeVisible(gain);
      gain.setTitle(lane.getTitle() + " gain");
      gain.setSliderStyle(juce::Slider::LinearHorizontal);
      gain.setRange(0, 200, 0.1);
      gain.setDoubleClickReturnValue(true, 100);
      gain.setTextValueSuffix("%");
      gain.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 22);
      gain.setScrollWheelEnabled(false);
      gain.setViewportIgnoreDragFlag(true);
      gain.setColour(juce::Slider::trackColourId, theme::kBrandYellow);
      gain.setColour(juce::Slider::thumbColourId, theme::kWhite);
      gain.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
      gain.onValueChange = [&board, this] {
        board.edit({Edit::Gain, number, static_cast<float>(gain.getValue() / 100)});
      };
      addAndMakeVisible(pan);
      pan.setTitle(lane.getTitle() + " pan");
      pan.onChange = [&board, this](float value) { board.edit({Edit::Pan, number, value}); };
      addAndMakeVisible(buttons);
      buttons.onCellClick = [&board, this](int cell) {
        constexpr Edit::Action actions[]{Edit::Mute, Edit::Solo, Edit::Invert};
        board.edit({actions[cell], number, buttons.isOn(cell) ? 0.0f : 1.0f});
      };
      addAndMakeVisible(copy);
      addAndMakeVisible(remove);
      copy.setTitle("Duplicate " + lane.getTitle());
      copy.setHelpText("Duplicate this lane and its settings.");
      remove.setTitle("Remove " + lane.getTitle());
      remove.setHelpText("Remove this lane. Undo restores it.");
      copy.onClick = [&board, index] { board.edit({Edit::Duplicate, index}); };
      remove.onClick = [safe = juce::Component::SafePointer<ParallelBoard>(&board), index] {
        juce::MessageManager::callAsync([safe, index] {
          if (safe != nullptr) {
            safe->edit({Edit::Remove, index});
          }
        });
      };
    }

    void sync(const ParallelMix& mix, bool removable) {
      if (!gain.isMouseButtonDown()) {
        gain.setValue(100 * mix.gain, juce::dontSendNotification);
      }
      pan.setValue(mix.pan);
      buttons.setOn(0, mix.mute);
      buttons.setOn(1, mix.solo);
      buttons.setOn(2, mix.invert);
      remove.setEnabled(removable);
    }

    void resized() override {
      const int y = getHeight() / 2;
      buttons.setTopRightPosition(getWidth() - 6, y - 37);
      gain.setBounds(0, y - 13, getWidth() - 44, 26);
      pan.setBounds(getWidth() - 44, y - 13, 44, Knob::heightFor(pan.knobSize()));
      for (auto* child : gain.getChildren()) {
        child->setTitle(gain.getTitle());
      }
      copy.setTopLeftPosition(6, y + 16);
      remove.setTopLeftPosition(38, y + 16);
    }

    void paint(juce::Graphics& graphics) override {
      const int y = getHeight() / 2;
      paint::text(graphics, "LANE " + juce::String(number + 1), {6, y - 37, 68, 20},
                  Fonts::mono(12), theme::kWhite);
    }
  };

  struct Canvas : juce::Component {
    std::function<void(juce::Graphics&)> draw;
    void paint(juce::Graphics& graphics) override { draw(graphics); }
  };

public:
  explicit ParallelBoard(ChainView& owner)
      : owner_(owner),
        pre_(owner.services_, ChainSide::head),
        post_(owner.services_, ChainSide::tail) {
    addAndMakeVisible(view_);
    view_.setViewedComponent(&canvas_, false);
    view_.setWantsKeyboardFocus(false);
    for (auto* bar : {&view_.getHorizontalScrollBar(), &view_.getVerticalScrollBar()}) {
      bar->setColour(juce::ScrollBar::thumbColourId, theme::kHighlight);
    }
    view_.setScrollBarsShown(true, true);
    view_.setScrollBarThickness(9);
    view_.setScrollOnDragMode(juce::Viewport::ScrollOnDragMode::all);
    canvas_.draw = [this](juce::Graphics& graphics) { drawRails(graphics); };
    wire(pre_);
    wire(post_);
    addAndMakeVisible(add_);
    add_.setHelpText("Add a parallel lane at 100% gain.");
    add_.onClick = [this] { edit({Edit::Add}); };
    addAndMakeVisible(limiter_);
    limiter_.setHelpText("Limit output peaks after the master gain.");
    limiter_.setToggleable(true);
    limiter_.onClick = [this] { edit({Edit::Limiter, 0, limiter_.isArmed() ? 0.0f : 1.0f}); };
  }

  void sync(const ChainState& state) {
    if (ghost_) {
      return;
    }
    limiter_.setArmed(state.parallelLimiter);
    const int count = static_cast<int>(state.parallelLanes.size());
    while (static_cast<int>(rows_.size()) < count) {
      auto& row = rows_.emplace_back(std::make_unique<Row>(*this, static_cast<int>(rows_.size())));
      canvas_.addAndMakeVisible(*row);
    }
    rows_.resize(count);
    for (auto& row : rows_) {
      row->items.clear();
      row->sync(state.parallelLanes[row->number], count > 1);
    }
    for (const auto& item : state.chain) {
      if (juce::isPositiveAndBelow(item.parallelLane, count)) {
        rows_[item.parallelLane]->items.push_back(item);
      }
    }
    layout();
  }

  void resized() override {
    auto bounds = getLocalBounds();
    auto toolbar = bounds.removeFromTop(30);
    add_.setTopLeftPosition(6, 3);
    limiter_.setTopRightPosition(toolbar.getRight() - 8, 3);
    view_.setBounds(bounds);
    layout();
  }

  void paint(juce::Graphics& graphics) override {
    paint::text(graphics, "PARALLEL", {0, 2, getWidth(), 22}, Fonts::mono(13), theme::kMuted,
                juce::Justification::centred);
  }

  void focus(const std::string& id) {
    for (auto* lane : lanes_) {
      if (auto* tile = lane->tileFor(id)) {
        tile->grabKeyboardFocus();
        return;
      }
    }
    add_.grabKeyboardFocus();
  }

  void tileDragStart(GalleryTile& tile, const juce::MouseEvent& event) override {
    if (dynamic_cast<AddTile*>(&tile)) {
      return;
    }
    moving_ = tile.blockId();
    ghost_ = std::make_unique<Ghost>(tile.createComponentSnapshot(tile.getLocalBounds()));
    addAndMakeVisible(*ghost_);
    tileDragMove(event);
  }

  void tileDragMove(const juce::MouseEvent& event) override {
    if (!ghost_) {
      return;
    }
    const auto point = event.getEventRelativeTo(this).getPosition();
    ghost_->setCentrePosition(point);
    const auto local = point - view_.getPosition();
    view_.autoScroll(local.x, local.y, 26, 16);
    const auto position = canvas_.getLocalPoint(this, point);
    drop_.reset();
    for (auto* lane : lanes_) {
      const auto bounds = lane->getBounds();
      if (lane->items().empty() || !bounds.expanded(gap / 2).contains(position)) {
        continue;
      }
      const int slot = juce::jlimit(0, static_cast<int>(lane->items().size()) - 1,
                                    (position.x - bounds.getX() + tile_ / 2 + gallery::kTileGap) /
                                        (tile_ + gallery::kTileGap));
      const int row = lane == &pre_    ? Edit::head
                      : lane == &post_ ? Edit::tail
                                       : lane->items().front().parallelLane;
      drop_ = Edit{Edit::Move, row, 0, moving_, slot};
      marker_ = {bounds.getX() + gallery::tileX(slot, tile_) - 8, bounds.getY(), 3, tile_};
      break;
    }
    canvas_.repaint();
  }

  void tileDragEnd(const juce::MouseEvent&) override {
    if (!ghost_) {
      return;
    }
    ghost_.reset();
    auto drop = std::exchange(drop_, std::nullopt);
    if (drop) {
      edit(*drop);
    }
    sync(owner_.services_.chain.state());
  }

  bool tileKey(GalleryTile&, const juce::KeyPress& key) override {
    if (key == juce::KeyPress::escapeKey && ghost_) {
      drop_.reset();
      ghost_.reset();
      sync(owner_.services_.chain.state());
      return true;
    }
    return false;
  }

private:
  void edit(const Edit& change) {
    if (owner_.services_.chain.editParallel(change) &&
        (change.action == Edit::Add || change.action == Edit::Duplicate)) {
      view_.setViewPosition(0, canvas_.getHeight());
    }
  }

  void wire(GalleryLane& lane) {
    canvas_.addAndMakeVisible(lane);
    lane.setRailEnds(lane.side() != ChainSide::head, lane.side() != ChainSide::tail);
    lane.onOpen = [this](const std::string& id) {
      if (owner_.onOpenBlock) {
        owner_.onOpenBlock(id);
      }
    };
    lane.onSwap = lane.onAdd = [this, side = lane.side()](const std::string& id) {
      if (owner_.onSelectTone) {
        owner_.onSelectTone(side, id);
      }
    };
    lane.onPaste = [this, side = lane.side()](int index) {
      owner_.services_.chain.pasteBlock(side, index);
    };
  }

  void layout() {
    if (rows_.empty() || view_.getHeight() <= 0) {
      return;
    }
    const auto& state = owner_.services_.chain.state();
    const int count = static_cast<int>(rows_.size());
    const int visible = std::min(count, 3);
    int longest = 1;
    for (const auto& row : rows_) {
      longest = std::max(longest, static_cast<int>(row->items.size()));
    }
    const int columns = longest + static_cast<int>(state.chainHead.size() + state.chainTail.size());
    const int available = view_.getWidth() - railWidth - 28 - (count > 3 ? 10 : 0) -
                          2 * gallery::kJunctionGap - (columns - 3) * gallery::kTileGap;
    const int rowHeight = (view_.getHeight() - 10 - (visible - 1) * gap) / visible;
    tile_ = juce::jlimit(86, gallery::kStereoTileSize, std::min(rowHeight, available / columns));
    const int pitch = std::max(tile_, rowHeight) + gap;
    const int height = std::max(view_.getHeight() - 10, count * pitch - gap);
    const int top = (height - (count - 1) * pitch - tile_) / 2;
    const int middle = (height - tile_) / 2;
    lanes_.clear();
    auto place = [&](GalleryLane& lane, const auto& items, int x, int y) {
      lane.setItems(items, tile_);
      lane.setCanPaste(state.canPasteBlock);
      lane.setTopLeftPosition(x, y);
      lanes_.push_back(&lane);
    };
    place(pre_, state.chainHead, railWidth + 12, middle);
    const int start = pre_.getRight() + gallery::kJunctionGap;
    int end = start, offset = 0;
    for (auto& row : rows_) {
      const int y = top + row->number * pitch;
      row->setBounds(0, y, railWidth, tile_);
      row->offset = offset;
      offset += static_cast<int>(row->items.size());
      place(row->lane, row->items, start, y);
      end = std::max(end, row->lane.getRight());
    }
    place(post_, state.chainTail, end + gallery::kJunctionGap, middle);
    canvas_.setSize(post_.getRight() + 16, height);
    canvas_.repaint();
  }

  void drawRails(juce::Graphics& graphics) {
    if (rows_.empty()) {
      return;
    }
    const int split = pre_.getRight() + gallery::kTileGap;
    const int join = post_.getX() - gallery::kTileGap;
    const int first = rows_.front()->lane.getBounds().getCentreY();
    const int last = rows_.back()->lane.getBounds().getCentreY();
    graphics.setColour(theme::kWhite);
    for (const int x : {split, join}) {
      graphics.fillRect(x - 1, first, 2, last - first);
    }
    for (const auto& row : rows_) {
      const int y = row->lane.getBounds().getCentreY();
      graphics.fillRect(split, y - 1, gallery::kTileGap, 2);
      graphics.fillRect(row->lane.getRight(), y - 1, join - row->lane.getRight(), 2);
    }
    const int y = pre_.getBounds().getCentreY();
    graphics.fillRect(pre_.getRight(), y - 1, gallery::kTileGap, 2);
    graphics.fillRect(join, y - 1, gallery::kTileGap, 2);
    for (auto* lane : {&pre_, &post_}) {
      paint::text(graphics, lane == &pre_ ? "PRE" : "POST",
                  {lane->getX(), lane->getY() - 22, tile_, 20}, Fonts::mono(12), theme::kMuted,
                  juce::Justification::centred);
    }
    if (drop_) {
      graphics.setColour(theme::kBrandYellow);
      graphics.fillRect(marker_);
    }
  }

  ChainView& owner_;
  Canvas canvas_;
  juce::Viewport view_;
  GalleryLane pre_, post_;
  std::vector<std::unique_ptr<Row>> rows_;
  std::vector<GalleryLane*> lanes_;
  ChromeTextButton add_{"+ LANE", help::Key::parallelMode};
  ChromeTextButton limiter_{"LIMITER", help::Key::parallelMode};
  int tile_ = 0;
  std::string moving_;
  std::optional<Edit> drop_;
  juce::Rectangle<int> marker_;
  std::unique_ptr<Ghost> ghost_;
};

ChainView::ChainView(Services& services)
    : services_(services),
      rail_(services),
      scroller_(std::make_unique<DragScroller>(DragScroller::Axis::horizontal)),
      column_(std::make_unique<Column>()) {
  addChildComponent(rail_);

  scroller_->setViewedComponent(column_.get(), false);
  scroller_->setFocusMargin(gallery::kEdgeFadeWidth);  // a focused tile clears the edge fade
  scroller_->onScroll = [this] { saveScroll(); };
  addAndMakeVisible(*scroller_);

  for (const auto side : kChainSides) {
    auto& l = *(laneViews_[static_cast<size_t>(side)] = std::make_unique<GalleryLane>(services_, side));
    column_->addChildComponent(l);
    l.onOpen = [this](const std::string& id) { if (onOpenBlock) onOpenBlock(id); };
    l.onSwap = [this, side](const std::string& id) { if (onSelectTone) onSelectTone(side, id); };
    l.onAdd = [this, side](const std::string& id) { if (onSelectTone) onSelectTone(side, id); };
    l.onPaste = [this, side](int index) { services_.chain.pasteBlock(side, index); };
    l.onSetBranch = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      if (services_.chain.setBranch(side, after) && keyboard) focusRouting(branchPoint_, {});
    };
    l.onSetMerge = [this, side](const std::string& after) {
      const bool keyboard = routingFocused();
      if (services_.chain.setMerge(side, after) && keyboard) focusRouting(mergePoint_, {});
    };
  }
  // A removed routing leaves the focus on the dot of the gap it was at: the
  // one after the block that was last ahead of the point.
  const auto lastTone = [this](ChainSide side) {
    const auto& items = native_.of(side);
    const auto at = std::find_if(items.rbegin(), items.rend(), [](const ChainItem& i) { return i.isTone(); });
    return at == items.rend() ? std::string() : at->blockId;
  };
  branchPoint_.dot = GalleryLane::makeJunction(services_, help::Key::branchJunction, "Remove branch", [this, lastTone] {
    const bool keyboard = routingFocused();
    const std::vector<std::string> ahead{lastTone(ChainSide::head)};
    if (services_.chain.clearBranch() && keyboard) focusRouting(branchPoint_, ahead);
  });
  mergePoint_.dot = GalleryLane::makeJunction(services_, help::Key::mergeJunction, "Remove merge", [this, lastTone] {
    const bool keyboard = routingFocused();
    const std::vector<std::string> ahead{lastTone(ChainSide::left), lastTone(ChainSide::right)};
    if (services_.chain.clearMerge() && keyboard) focusRouting(mergePoint_, ahead);
  });
  column_->addChildComponent(*branchPoint_.dot);
  column_->addChildComponent(*mergePoint_.dot);
  column_->points = {&branchPoint_, &mergePoint_};
  // Tab walks the column in signal order.
  int order = 0;
  for (juce::Component* c : std::initializer_list<juce::Component*>{
           &lane(ChainSide::head), branchPoint_.dot.get(), &lane(ChainSide::left), &lane(ChainSide::right),
           mergePoint_.dot.get(), &lane(ChainSide::tail)})
    c->setExplicitFocusOrder(++order);

  services_.chain.addListener(this);
  syncFromNative();
}

ChainView::~ChainView() { services_.chain.removeListener(this); }

int ChainView::tileSize() const { return gallery::tileSize(stereo()); }

// State
void ChainView::chainChanged(const ChainState&) { syncFromNative(); }

// Resync the optimistic lanes only when native reports new state and no
// drag is in flight.
void ChainView::syncFromNative() {
  const auto& state = services_.chain.state();
  if (state.parallelEnabled) {
    if (!parallel_) {
      if (dragging_) {
        finishSort();
      }
      rail_.setVisible(false);
      scroller_->setVisible(false);
      parallel_ = std::make_unique<ParallelBoard>(*this);
      addAndMakeVisible(*parallel_);
      resized();
    }
    parallel_->sync(state);
    return;
  }
  if (parallel_) {
    parallel_.reset();
    scroller_->setVisible(true);
    resized();
  }
  for (const auto side : kChainSides) native_.of(side) = state.lane(side);
  if (rail_.isVisible() != stereo()) {
    // The rail takes (or frees) its column, so the scroller has to move too.
    rail_.setVisible(stereo());
    resized();
  }
  // The chains reach the output as one mono signal: a mono rig, or a merge
  // an amp follows. Any other merge keeps the pans: they place the chains
  // on the bus the shared blocks process.
  const bool mergedMono = state.stereoEnabled && state.stereoOutput && state.merge && state.merge->mono;
  rail_.setMonoSum(state.stereoEnabled && (!state.stereoOutput || mergedMono), mergedMono);
  if (!dragging_) {
    lanes_ = native_;
    applyLanes();
  }
}

void ChainView::applyLanes() {
  const auto& state = services_.chain.state();
  const int tile = tileSize();
  // Reparenting a tile across lanes clears JUCE focus, including when a
  // keyboard move is committed or cancelled. Restore the same block.
  std::string focusedId;
  if (auto* focused = dynamic_cast<GalleryTile*>(juce::Component::getCurrentlyFocusedComponent()))
    if (isParentOf(focused)) focusedId = focused->blockId();
  // A block that changed lanes keeps its tile. Mid-drag this is what keeps
  // the gesture alive: the tile under the pointer is the component JUCE
  // delivers the drag to, and rebuilding the lane it left would destroy it
  // (the pointer's events would then go nowhere, the ghost stuck where it
  // crossed). Off-drag it just saves rebuilding a tile the resync moved.
  for (const auto to : kChainSides)
    for (const auto from : kChainSides) {
      if (from == to) continue;
      for (const auto& item : lanes_.of(to))
        if (lane(from).tileFor(item.blockId) != nullptr && lane(to).tileFor(item.blockId) == nullptr)
          lane(to).adoptTile(lane(from).releaseTile(item.blockId));
    }
  for (const auto side : kChainSides) {
    lane(side).setItems(lanes_.of(side), tile);
    lane(side).setVisible(live(side));
    lane(side).setCanPaste(state.canPasteBlock);
  }
  applyRouting(!dragging_);
  describeTiles();
  layoutColumn();
  if (!focusedId.empty())
    if (const auto side = lanes_.sideOf(focusedId))
      if (auto* moved = lane(*side).tileFor(focusedId))
        if (moved->isShowing() && !moved->hasKeyboardFocus(false)) moved->grabKeyboardFocus();
}

std::optional<ChainSide> ChainView::laneBefore(ChainSide side, ChainSide home) const {
  if (side == ChainSide::tail) return home;
  if (isChain(side) && live(ChainSide::head)) return ChainSide::head;
  return std::nullopt;
}

std::optional<ChainSide> ChainView::laneAfter(ChainSide side, ChainSide home) const {
  if (side == ChainSide::head) return home;
  if (isChain(side) && live(ChainSide::tail)) return ChainSide::tail;
  return std::nullopt;
}

// Routing is made and removed in stereo mode, and there is one branch and
// one merge: a chain's gaps offer what the rig does not have yet, and a
// routing that is set shows the dot that removes it.
void ChainView::applyRouting(bool interactive) {
  const bool on = stereo() && interactive;
  const bool branched = live(ChainSide::head), merged = live(ChainSide::tail);
  for (const auto side : kChainSides) lane(side).setRouting(stereo(), on && !branched, on && !merged);
  branchPoint_.dot->setVisible(on && branched);
  mergePoint_.dot->setVisible(on && merged);
}

bool ChainView::routingFocused() const {
  return branchPoint_.dot->hasKeyboardFocus(false) || mergePoint_.dot->hasKeyboardFocus(false) ||
         std::any_of(laneViews_.begin(), laneViews_.end(), [](const auto& l) { return l->gapFocused(); });
}

// A routing edit made from the keyboard keeps the focus on the routing
// controls: the point's own dot once it is set; once it is removed, the
// chain dot after one of `ahead`, else the first there is.
void ChainView::focusRouting(const Junction& point, const std::vector<std::string>& ahead) {
  if (point.dot->isShowing()) return point.dot->grabKeyboardFocus();
  for (const auto& id : ahead)
    if (!id.empty())
      for (const auto side : {ChainSide::left, ChainSide::right})
        if (lane(side).focusGap(id)) return;
  if (!lane(ChainSide::left).focusGap({}) && !lane(ChainSide::right).focusGap({})) a11y::focusFirst(*this);
}

void ChainView::focusTile(const std::string& blockId) {
  if (parallel_) {
    parallel_->focus(blockId);
    return;
  }
  GalleryTile* tile = nullptr;
  if (const auto side = lanes_.sideOf(blockId)) tile = lane(*side).tileFor(blockId);
  if (tile != nullptr && tile->isShowing()) tile->grabKeyboardFocus();
  else a11y::focusFirst(*this);
}

// What a screen reader reads after a tile's name, on every visit: its lane
// (the lane group's own title), position and state, then the keys. The move
// keys are spoken when a move starts ("Moving ...").
void ChainView::describeTiles() {
  for (const auto side : kChainSides) {
    if (!live(side)) continue;
    const auto& items = lanes_.of(side);
    for (size_t i = 0; i < items.size(); ++i) {
      const auto& item = items[i];
      auto* tile = lane(side).tileFor(item.blockId);
      if (tile == nullptr) continue;
      juce::String text = lane(side).getTitle() + ", position " + juce::String(static_cast<int>(i) + 1) + " of " +
                          juce::String(static_cast<int>(items.size()));
      if (item.isTone()) {
        text << (item.params.enabled ? ", enabled" : ", bypassed")
             << (item.loadFailed ? ", load failed" : item.modelLoading || !item.loaded ? ", loading" : ", loaded");
      } else {
        text << ", add tone slot";
      }
      tile->setDescription(text + ". Enter opens, Space moves, Shift+F10 for more.");
    }
  }
}

std::optional<ChainSide> ChainView::Lanes::sideOf(const std::string& id) const {
  for (const auto side : kChainSides)
    if (find(side, id) != nullptr) return side;
  return std::nullopt;
}

const ChainItem* ChainView::Lanes::find(ChainSide side, const std::string& id) const {
  const auto& lane = of(side);
  const auto at = std::find_if(lane.begin(), lane.end(), [&](const ChainItem& i) { return i.blockId == id; });
  return at == lane.end() ? nullptr : &*at;
}

// Layout. The scroller fills the column, so a stretched column (see
// PluginRoot::setStretch) centres the lanes in the extra room (layoutColumn)
// while the title keeps its place under the header.
void ChainView::resized() {
  if (parallel_) {
    parallel_->setBounds(getLocalBounds().reduced(kPadX, 8));
    return;
  }
  auto area = getLocalBounds().reduced(kPadX, kPadY);
  if (stereo()) rail_.setBounds(area.removeFromLeft(StereoPanRail::kWidth).withSizeKeepingCentre(
      StereoPanRail::kWidth, rail_.getHeight()));
  scroller_->setBounds(area);
  layoutColumn();
}

// The lanes left to right in signal order: head, chains, tail. The chains
// are the rows (one in mono, two in stereo); a shared lane sits on the
// middle line between them. A branch or merge point is the junction gap
// between a shared lane and the chains, where their rails meet.
void ChainView::layoutColumn() {
  const int tile = tileSize();
  const int gap = gallery::kTileGap;
  const int junction = gallery::kJunctionGap;
  const bool twoRows = stereo();
  const bool branched = live(ChainSide::head), merged = live(ChainSide::tail);
  const int lanesHeight = twoRows ? tile * 2 + gallery::kLaneGap : tile;
  const int height = scroller_->getHeight();
  const int top = (height - lanesHeight) / 2;
  const int bottom = top + lanesHeight - tile;
  const int middle = (top + bottom) / 2;

  auto& head = lane(ChainSide::head);
  auto& left = lane(ChainSide::left);
  auto& right = lane(ChainSide::right);
  auto& tail = lane(ChainSide::tail);
  column_->topRow = top + tile / 2.0f;
  column_->bottomRow = bottom + tile / 2.0f;
  const auto place = [&](Junction& point, int x, int sharedEdge, int leftEdge, int rightEdge) {
    point.x = x;
    point.sharedEdge = sharedEdge;
    point.leftEdge = leftEdge;
    point.rightEdge = rightEdge;
    point.dot->setBounds(x - gap / 2, middle, gap, tile);
  };

  // Each lane's rail runs on to the edge a branch or merge point meets.
  head.setRailEnds(false, branched);
  left.setRailEnds(branched, merged);
  right.setRailEnds(branched, merged);
  tail.setRailEnds(merged, false);

  int x = gallery::kEdgeFadeWidth;
  branchPoint_.x.reset();
  if (branched) {
    head.setTopLeftPosition(x, middle);
    x += head.getWidth();
    place(branchPoint_, x + junction / 2, x, x + junction, x + junction);
    x += junction;
  }
  left.setTopLeftPosition(x, top);
  right.setTopLeftPosition(x, bottom);
  const int leftEnd = x + left.getWidth();
  const int rightEnd = twoRows ? x + right.getWidth() : leftEnd;
  x = std::max(leftEnd, rightEnd);
  mergePoint_.x.reset();
  if (merged) {
    place(mergePoint_, x + junction / 2, x + junction, leftEnd, rightEnd);
    x += junction;
    tail.setTopLeftPosition(x, middle);
    x += tail.getWidth();
  }

  column_->setSize(std::max(scroller_->getWidth(), x + gallery::kEdgeFadeWidth), height);
  column_->repaint();

  // Restore the persisted offset once the scroller has its size (an offset
  // past the end, the chain shrank, clamps on assignment).
  if (restorePending_ && scroller_->getWidth() > 0 && !lanes_.of(ChainSide::left).empty()) {
    restorePending_ = false;
    const int saved = services_.prefs.session[UiPrefs::kChainScroll].getIntValue();
    if (saved > 0) scroller_->setViewPosition(saved, 0);
  }
}

void ChainView::saveScroll() {
  if (restorePending_) return;  // layout clamps before the restore, not the user
  services_.prefs.session[UiPrefs::kChainScroll] = juce::String(scroller_->getViewPositionX());
}

void ChainView::returnToGallery() {
  services_.prefs.session.erase(UiPrefs::kChainScroll);
  scroller_->setViewPosition(0, 0);
}

void ChainView::paint(juce::Graphics& g) {
  if (stereo() || parallel_) {
    return;
  }
  // Mono-only section title in the top-left dead space, aligned with the
  // first tile (the lane's edge-fade inset).
  const auto font = Fonts::mono(kTitleSize);
  const int x = scroller_->getX() + gallery::kEdgeFadeWidth;
  paint::text(g, "SIGNAL CHAIN", {x, kPadY, 300, juce::roundToInt(kTitleSize * 1.2f)}, font,
              theme::kWhite);
}

// Fade the lanes out under the gutters as they scroll.
void ChainView::paintOverChildren(juce::Graphics& g) {
  if (parallel_) {
    return;
  }
  paint::edgeFades(g, scroller_->getBounds().toFloat(), gallery::kEdgeFadeWidth, juce::Colours::black);
}

// Sorting: pointer + keyboard
void ChainView::beginSort(GalleryTile& tile, bool pointer) {
  dragging_ = true;
  keyboardSort_ = !pointer;
  activeId_ = tile.blockId();
  originSide_ = native_.sideOf(activeId_).value_or(ChainSide::left);
  lanes_ = native_;
  duplicating_ = false;
  applyRouting(false);
}

void ChainView::tileDragStart(GalleryTile& tile, const juce::MouseEvent& e) {
  if (dragging_) finishSort();
  beginSort(tile, /*pointer=*/true);

  // The tile itself travels with the pointer; a hidden placeholder holds its
  // slot, which reveals the ghost rail behind it.
  auto* host = findParentComponentOfClass<OverlayHost>();
  if (host != nullptr) {
    auto& overlay = host->overlayLayer();
    ghost_ = std::make_unique<Ghost>(tile.createComponentSnapshot(tile.getLocalBounds()));
    const auto tileInOverlay = overlay.getLocalArea(&tile, tile.getLocalBounds());
    grabOffset_ = overlay.getLocalPoint(e.eventComponent, e.getPosition()) - tileInOverlay.getPosition();
    ghost_->setTopLeftPosition(tileInOverlay.getPosition());
    overlay.addAndMakeVisible(*ghost_);
  }
  markActive();
  if (tile.isShowing()) tile.grabKeyboardFocus();  // Escape cancels
  if (e.mods.isAltDown()) setDuplicateStandIn(true);
}

void ChainView::markActive() {
  const auto side = lanes_.sideOf(activeId_);
  if (!side) return;
  if (keyboardSort_) {
    if (auto* tile = lane(*side).tileFor(activeId_)) {
      tile->setTravelling(true);
      if (tile->isShowing()) tile->grabKeyboardFocus();
    }
  } else {
    lane(*side).setPlaceholder(activeId_);
  }
}

// Insert (or remove) the ⌥-duplicate stand-in: an inert copy of the dragged
// block pinned at its home slot. With the home slot visibly occupied the
// same gesture reads as pulling a *copy* out. Rebuilt from native state so
// toggling ⌥ mid-drag also undoes any optimistic cross-lane reflow.
void ChainView::setDuplicateStandIn(bool on) {
  const auto* item = native_.find(originSide_, activeId_);
  if (item == nullptr || item->isInsert) return;  // inserts have nothing to duplicate
  duplicating_ = on;
  lanes_ = native_;
  if (on) {
    auto& home = lanes_.of(originSide_);
    const int index = static_cast<int>(std::find_if(home.begin(), home.end(), [&](const ChainItem& i) {
                                         return i.blockId == activeId_;
                                       }) - home.begin());
    ChainItem standIn = *item;
    standIn.blockId = kStandInId;
    home.insert(home.begin() + index, standIn);
  }
  applyLanes();
  markActive();
}

// Move the active item to `index` in `side` (same-lane sort, or the live
// cross-lane reflow: the target lane parts to make room). On an unrouted
// rig empty slots are lane anchors and never change lanes; on a routed rig
// an empty slot is carried across like a block (that is how room is made in
// a lane that ends on a block at a branch or merge point).
void ChainView::moveActiveTo(ChainSide side, int index) {
  const auto from = lanes_.sideOf(activeId_);
  if (!from) return;
  auto& source = lanes_.of(*from);
  const int oldIndex = static_cast<int>(std::find_if(source.begin(), source.end(), [&](const ChainItem& i) {
                                          return i.blockId == activeId_;
                                        }) - source.begin());
  if (*from == side) {
    const int clamped = juce::jlimit(0, static_cast<int>(source.size()) - 1, index);
    if (clamped == oldIndex) return;
    arrayMove(source, oldIndex, clamped);
  } else {
    const bool routed = live(ChainSide::head) || live(ChainSide::tail);
    if (!live(side) || (source[static_cast<size_t>(oldIndex)].isInsert && !routed)) return;
    ChainItem item = source[static_cast<size_t>(oldIndex)];
    source.erase(source.begin() + oldIndex);
    auto& target = lanes_.of(side);
    const int clamped = juce::jlimit(0, static_cast<int>(target.size()), index);
    target.insert(target.begin() + clamped, item);
    lane(*from).setPlaceholder({});
  }
  applyLanes();
  markActive();
}

void ChainView::tileDragMove(const juce::MouseEvent& e) {
  if (!dragging_ || ghost_ == nullptr) return;
  if (e.mods.isAltDown() != duplicating_) setDuplicateStandIn(e.mods.isAltDown());

  auto& overlay = *ghost_->getParentComponent();
  const auto pointer = overlay.getLocalPoint(e.eventComponent, e.getPosition());
  ghost_->setTopLeftPosition(pointer - grabOffset_);

  // Target by the dragged tile's centre: ahead of the branch point it is
  // over the head, past the merge point over the tail, between them over
  // the chain whose band it is in. Then the slot under it, landing after
  // the hovered tile once the centre has passed the hovered tile's centre.
  const auto centre = column_->getLocalPoint(&overlay, ghost_->getBounds().getCentre());
  const int tile = tileSize();
  ChainSide side = ChainSide::left;
  if (branchPoint_.x && centre.x < *branchPoint_.x) {
    side = ChainSide::head;
  } else if (mergePoint_.x && centre.x >= *mergePoint_.x) {
    side = ChainSide::tail;
  } else if (stereo()) {
    const int seam = lane(ChainSide::left).getBottom() + gallery::kLaneGap / 2;
    side = centre.y < seam ? ChainSide::left : ChainSide::right;
  }
  auto& target = lane(side);
  const int count = static_cast<int>(target.items().size());
  if (count == 0) {
    moveActiveTo(side, 0);  // a lane the drag itself emptied
    return;
  }
  const int localX = centre.x - target.getX();
  const int slot = juce::jlimit(0, count - 1, juce::roundToInt(std::floor(localX / static_cast<float>(tile + gallery::kTileGap))));
  const auto from = lanes_.sideOf(activeId_);
  if (from && *from == side) {
    moveActiveTo(side, slot);
  } else {
    const int hoveredCentre = target.getX() + gallery::tileX(slot, tile) + tile / 2;
    const bool landAfter = centre.x > hoveredCentre;
    moveActiveTo(side, localX >= gallery::laneWidth(count, tile) ? count : slot + (landAfter ? 1 : 0));
  }
}

void ChainView::tileDragEnd(const juce::MouseEvent&) {
  if (!dragging_) return;
  commitSort();
}

// Commit to native: ⌥-drop clones instead of moving; a lane change is one
// moveBlock (exact final index); a same-lane shuffle is one reorder. The
// chainChanged resync converges the optimistic state.
void ChainView::commitSort() {
  const auto side = lanes_.sideOf(activeId_);
  const std::string id = activeId_;
  const bool duplicating = duplicating_;
  const auto origin = originSide_;
  Lanes lanes = lanes_;
  finishSort();
  if (!side) return;

  const auto& items = lanes.of(*side);
  const int finalIndex = static_cast<int>(std::find_if(items.begin(), items.end(), [&](const ChainItem& i) {
                                            return i.blockId == id;
                                          }) - items.begin());
  if (finalIndex >= static_cast<int>(items.size())) return;

  if (duplicating && !items[static_cast<size_t>(finalIndex)].isInsert) {
    services_.chain.duplicateBlock(id, *side, finalIndex);
    return;
  }
  if (origin != *side) {
    services_.chain.moveBlockToChain(id, *side, finalIndex);
    return;
  }
  if (idsOf(native_.of(*side)) != idsOf(items)) services_.chain.reorderBlocks(idsOf(items));
}

void ChainView::finishSort() {
  dragging_ = false;
  keyboardSort_ = false;
  duplicating_ = false;
  ghost_.reset();
  for (const auto side : kChainSides) {
    lane(side).setPlaceholder({});
    // The tile follows the item across lanes, so look for it in each.
    if (auto* tile = lane(side).tileFor(activeId_)) tile->setTravelling(false);
  }
  activeId_.clear();
  lanes_ = native_;
  applyLanes();
}

// Keyboard sorting: Space on a focused tile picks it up (Enter opens),
// arrows snap it one slot per press, Space/Enter drops, Escape cancels.
// Left and right step off a lane's end into the next lane in signal order;
// up and down cross between the chains, and leave a shared lane for the
// Left or the Right chain.
bool ChainView::tileKey(GalleryTile& tile, const juce::KeyPress& key) {
  const bool pick = key == juce::KeyPress::spaceKey || key == juce::KeyPress::returnKey;
  if (dragging_ && key == juce::KeyPress::escapeKey) {
    finishSort();
    help::announce("Move cancelled");
    return true;
  }
  if (!dragging_) {
    if (!pick) return false;
    beginSort(tile, /*pointer=*/false);
    markActive();
    help::announce("Moving " + tile.getTitle() + ". Use arrow keys to move, Space to drop, Escape to cancel.");
    return true;
  }
  if (!keyboardSort_ || tile.blockId() != activeId_) return false;
  if (pick) {
    commitSort();
    help::announce("Move complete");
    return true;
  }
  const auto side = lanes_.sideOf(activeId_);
  if (!side) return false;
  const int index = lane(*side).indexOf(activeId_);
  const bool left = key == juce::KeyPress::leftKey, up = key == juce::KeyPress::upKey;
  const int count = static_cast<int>(lanes_.of(*side).size());
  // Into a lane at its near end: its start coming from a lane ahead of it,
  // its end otherwise.
  const auto enter = [&](ChainSide to, bool atStart) {
    moveActiveTo(to, atStart ? 0 : static_cast<int>(lanes_.of(to).size()));
  };
  // Where two chains are next: the one the block came from.
  const auto home = isChain(originSide_) ? originSide_ : ChainSide::left;
  if (left || key == juce::KeyPress::rightKey) {
    const auto next = left ? laneBefore(*side, home) : laneAfter(*side, home);
    if (next && index == (left ? 0 : count - 1)) enter(*next, !left);
    else moveActiveTo(*side, index + (left ? -1 : 1));
  } else if (up || key == juce::KeyPress::downKey) {
    if (!stereo()) return false;
    const auto chain = up ? ChainSide::left : ChainSide::right;
    if (!isChain(*side)) enter(chain, *side == ChainSide::head);
    else if (*side != chain) moveActiveTo(chain, index);
  } else {
    return false;
  }
  // The travelling tile stays in view, as it would under a finger.
  if (const auto now = lanes_.sideOf(activeId_))
    if (auto* moved = lane(*now).tileFor(activeId_)) {
      scroller_->reveal(*moved, gallery::kEdgeFadeWidth);
      // A lane is only worth naming while there is more than one.
      const auto where = services_.chain.state().severalLanes() ? lane(*now).getTitle().toLowerCase() + ", " : juce::String();
      help::announce(moved->getTitle() + ", " + where + "position " + juce::String(lane(*now).indexOf(activeId_) + 1));
    }
  return true;
}

bool ChainView::keyPressed(const juce::KeyPress& key) {
  if (dragging_ && key == juce::KeyPress::escapeKey) {
    finishSort();
    return true;
  }
  return false;
}

}  // namespace t3k::ui
