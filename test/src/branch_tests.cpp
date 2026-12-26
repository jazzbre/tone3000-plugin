// Chain branch tests
//
// The branch of a stereo rig (see setChainBranch in ProcessorChain.cpp and
// plugin/docs/chain-merge-spec.md): the Head lane is shared ahead of the two
// chains, runs once and feeds both. These pin the feature's contracts:
//
//   - branching requires stereo mode and a slot of the Left or Right chain,
//   - "branch here" moves that chain's blocks up to the slot into the head,
//     and removing the branch puts them back at the front of that chain,
//   - both chains audibly receive the head's processed signal (both channels
//     identical when the chains are empty), and removing the branch restores
//     independent chains,
//   - a rig has one branch, and it does not move: a second is rejected,
//   - the branch is tied to no block: blocks move across it freely and no
//     edit removes it,
//   - swapChains leaves the head alone, mono mode plays the head into the
//     Left chain, and the branch survives a state round trip,
//   - a branched stereo rig has a mono source: the input mode is forced off
//     the stereo feeds,
//   - the head holds exactly what is put in it, and the chains' baseline of
//     free slots counts the head's columns.
//
// Chains are seeded through setStateInformation with the IR bytes embedded
// (ModelCache), so loads are cache-first and never touch the network.
// (The rig is shared with duplicate_tests.cpp via chain_test_helpers.h:
// ChainTestProcessor, the block-tree builders, and stereo drive/compare.)
#include "Processor.h"
#include "chain_test_helpers.h"

#include <gtest/gtest.h>

#include <utility>
#include <vector>

namespace {

constexpr int kBlock = 512;

using Ids = LaneIds;

TEST(ChainBranchTest, RequiresStereoAndASlotOfAChain) {
  ChainTestProcessor proc;

  // Mono mode: no second chain to branch.
  EXPECT_FALSE(proc.setChainBranch("left", "whatever"));

  proc.setStereoMode(true);
  EXPECT_FALSE(proc.setChainBranch("left", "not-a-block"));
  EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
  EXPECT_FALSE(proc.getChainState(-1)["chainHead"].isArray());
  // Nothing to clear either.
  EXPECT_FALSE(proc.clearChainBranch());

  // Any slot of a chain will do, an empty one included, but only on the
  // chain named, and the head is not a chain.
  const juce::var state = proc.getChainState(-1);
  const std::string insertId = (*state["chain"].getArray())[0]["blockId"].toString().toStdString();
  EXPECT_FALSE(proc.setChainBranch("right", insertId));
  EXPECT_FALSE(proc.setChainBranch("head", insertId));
  EXPECT_TRUE(proc.setChainBranch("left", insertId));
  EXPECT_TRUE(proc.getChainState(-1)["branch"].isObject());
  EXPECT_TRUE(proc.clearChainBranch());
}

// "Branch here" from either chain: that chain's blocks up to the slot become
// the head, the other chain is left alone, and removing the branch puts the
// shared blocks back at the front of the chain they came from.
TEST(ChainBranchTest, BranchHereMovesTheStartOfThatChainIntoTheHead) {
  for (const bool fromRight : {false, true}) {
    SCOPED_TRACE(fromRight ? "from the right chain" : "from the left chain");
    ChainTestProcessor proc;
    if (fromRight)
      seedStereoChains(proc, {"blk-r"}, {"blk-a", "blk-b", "blk-c"});
    else
      seedStereoChains(proc, {"blk-a", "blk-b", "blk-c"}, {"blk-r"});
    const char* side = fromRight ? "right" : "left";
    const char* chain = fromRight ? "chainRight" : "chain";
    const char* other = fromRight ? "chain" : "chainRight";

    ASSERT_TRUE(proc.setChainBranch(side, "blk-b"));
    {
      const juce::var state = proc.getChainState(-1);
      ASSERT_TRUE(state["branch"].isObject());
      EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a", "blk-b"}));
      // Each row still shows kMinLaneSlots columns, the head's included.
      EXPECT_EQ(laneOf(state, chain), (Ids{"blk-c", "+", "+"}));
      EXPECT_EQ(laneOf(state, other), (Ids{"blk-r", "+", "+"}));
    }

    ASSERT_TRUE(proc.clearChainBranch());
    {
      const juce::var state = proc.getChainState(-1);
      EXPECT_FALSE(state["branch"].isObject());
      EXPECT_FALSE(state["chainHead"].isArray());
      EXPECT_EQ(laneOf(state, chain), (Ids{"blk-a", "blk-b", "blk-c", "+", "+"}));
      EXPECT_EQ(laneOf(state, other), (Ids{"blk-r", "+", "+", "+", "+"}));
    }
    ASSERT_TRUE(proc.undoChain());
    EXPECT_EQ(laneOf(proc.getChainState(-1), "chainHead"), (Ids{"blk-a", "blk-b"}));
  }
}

TEST(ChainBranchTest, FeedsBothChainsFromTheHead) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);

  // Left lane: one cab IR. Right lane: empty (pass-through).
  seedStereoChains(proc, {"blk-a"}, {});
  ASSERT_TRUE(waitForChainLoaded(proc)) << "IR block never finished loading from cache";

  // Independent chains: left is convolved (and padded -18 dB), right is the
  // dry input; the channels must differ substantially.
  const auto in = makeNoise(240 * kBlock, 1234, 0.25f);
  {
    const auto [l, r] = processStereo(proc, in);
    EXPECT_GT(settledMaxChannelDiff(l, r), 0.01f) << "independent chains should differ";
  }

  // Branch: the IR is shared ahead of both chains.
  letAudioGoIdle();
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
    // A branched chain has one mono source; the stereo fold is forced off.
    EXPECT_EQ(state["inputMode"].toString(), "left");
  }

  // Both chains are empty, so both channels carry the head's output.
  {
    const auto [l, r] = processStereo(proc, makeNoise(240 * kBlock, 5678, 0.25f));
    EXPECT_LT(settledMaxChannelDiff(l, r), 1e-4f) << "branched chains should carry one signal";
  }

  // Revert: independent chains again.
  letAudioGoIdle();
  ASSERT_TRUE(proc.clearChainBranch());
  EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
  {
    const auto [l, r] = processStereo(proc, makeNoise(240 * kBlock, 9012, 0.25f));
    EXPECT_GT(settledMaxChannelDiff(l, r), 0.01f) << "clearing the branch must restore both chains";
  }

  // While branched, the stereo input fold is rejected (L/R still work).
  letAudioGoIdle();
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  proc.setInputMode(TONE3000Processor::InputMode::Stereo);
  EXPECT_EQ(proc.getInputMode(), TONE3000Processor::InputMode::Left);
  proc.setInputMode(TONE3000Processor::InputMode::Right);
  EXPECT_EQ(proc.getInputMode(), TONE3000Processor::InputMode::Right);
}

// The dual-cab rig: one amp shared in the head, the *same* cab IR on each
// chain. Both channels run identical processing after the branch, so the
// output must be dual mono, across host rates and oversampling factors (each
// lane owns its own IR island and boundary path; any per-lane state
// divergence shows up here as an inter-channel level or time offset).
TEST(ChainBranchTest, BranchedIdenticalCabsStayDualMono) {
  struct Config {
    double hostRate;
    bool oversample;
  };
  for (const Config cfg :
       {Config{48000.0, false}, Config{48000.0, true}, Config{44100.0, false},
        Config{44100.0, true}}) {
    SCOPED_TRACE(juce::String(cfg.hostRate, 0) + " Hz, oversampling " +
                 (cfg.oversample ? "8x" : "off"));

    ChainTestProcessor proc;
    proc.setPlayConfigDetails(2, 2, cfg.hostRate, kBlock);
    if (cfg.oversample) {
      proc.parameters.getParameter("osEnabled")->setValueNotifyingHost(1.0f);
      proc.parameters.getParameter("osFactor")->setValueNotifyingHost(1.0f);  // index 2 = 8x
    }
    proc.prepareToPlay(cfg.hostRate, kBlock);

    juce::ValueTree state("ChainSnapshot");
    state.setProperty("stereoEnabled", true, nullptr);
    juce::ValueTree left("ChainBlocks");
    left.appendChild(makeNamBlockTree("blk-amp", 1, 100), nullptr);
    left.appendChild(makeIrBlockTree("blk-cab-l", 2, 200), nullptr);
    state.appendChild(left, nullptr);
    juce::ValueTree right("RightChainBlocks");
    right.appendChild(makeIrBlockTree("blk-cab-r", 3, 300), nullptr);
    state.appendChild(right, nullptr);
    proc.restoreFromTree(state);
    ASSERT_TRUE(waitForChainLoaded(proc)) << "blocks never finished loading from cache";

    letAudioGoIdle();
    ASSERT_TRUE(proc.setChainBranch("left", "blk-amp"));

    const auto [l, r] = processStereo(proc, makeNoise(240 * kBlock, 4242, 0.1f));
    const float diff = settledMaxChannelDiff(l, r);
    if (diff >= 1e-4f) {
      // Characterize the mismatch: pure gain (RMS ratio) vs time offset
      // (cross-correlation lag of R against L).
      double rmsL = 0.0, rmsR = 0.0;
      for (size_t i = 48000; i < l.size(); ++i) {
        rmsL += static_cast<double>(l[i]) * l[i];
        rmsR += static_cast<double>(r[i]) * r[i];
      }
      const int lag = bestCorrelationLag(r, l, 64000, 8192, 4096);
      ADD_FAILURE() << "channels diverged: maxDiff=" << diff
                    << " rmsR/rmsL=" << std::sqrt(rmsR / std::max(rmsL, 1e-30))
                    << " bestLag(R vs L)=" << lag;
    }
  }
}

// One full amp + cab rig, in the two configurations the user A/Bs by
// toggling chain modes: mono chain mode ([amp, ir] processing both
// channels), or stereo mode with the same [amp, ir] on the left, a second
// identical ir on the right, branched between amp and cab.
std::pair<std::vector<float>, std::vector<float>> runAmpIrSetup(bool branched,
                                                                const char* irFile,
                                                                const std::vector<float>& in) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);

  juce::ValueTree state("ChainSnapshot");
  state.setProperty("stereoEnabled", branched, nullptr);
  juce::ValueTree left("ChainBlocks");
  left.appendChild(makeNamBlockTree("blk-amp", 1, 100), nullptr);
  left.appendChild(makeIrBlockTree("blk-cab-l", 2, 200, irFile), nullptr);
  state.appendChild(left, nullptr);
  juce::ValueTree right("RightChainBlocks");
  if (branched)
    right.appendChild(makeIrBlockTree("blk-cab-r", 3, 300, irFile), nullptr);
  state.appendChild(right, nullptr);
  proc.restoreFromTree(state);
  EXPECT_TRUE(waitForChainLoaded(proc)) << "blocks never finished loading from cache";

  if (branched) {
    letAudioGoIdle();
    EXPECT_TRUE(proc.setChainBranch("left", "blk-amp"));
  }
  return processStereo(proc, in);
}

// The A/B with a *mono* cab IR: mono chain mode and the
// branched dual-cab rig are the same processing graph, so their outputs
// must match channel-for-channel.
TEST(ChainBranchTest, BranchedDualCabMatchesMonoChainMode) {
  const auto in = makeNoise(240 * kBlock, 777, 0.1f);
  const auto [ml, mr] = runAmpIrSetup(false, "cab-ir-test.wav", in);
  const auto [bl, br] = runAmpIrSetup(true, "cab-ir-test.wav", in);
  EXPECT_LT(settledMaxChannelDiff(ml, bl), 1e-4f) << "left channel drifted from mono mode";
  EXPECT_LT(settledMaxChannelDiff(mr, br), 1e-4f) << "right channel drifted from mono mode";
}

// A *stereo* IR file is the one rig where the mono↔branched A/B hears a real
// difference, by design: mono chain mode runs it in true stereo (L and R
// convolve different kernels: a wide, decorrelated image), while stereo
// mode's lanes are mono, so each cab instance uses only the IR's first
// channel. The branched output is still perfect dual mono; it just isn't
// the mono-mode sound (the IR's second-channel content is gone).
TEST(ChainBranchTest, StereoIrDiffersBetweenMonoAndBranchedByDesign) {
  // The reverb IR's kernel is over a second long, so startup transients
  // (block wet fades, the chain-edit fade around setChainBranch) ring far
  // past the usual settle window; run longer and skip past a full tail.
  const auto in = makeNoise(480 * kBlock, 888, 0.1f);
  const size_t skip = 168000;
  const auto [ml, mr] = runAmpIrSetup(false, "reverb-ir-stereo-test.wav", in);
  const auto [bl, br] = runAmpIrSetup(true, "reverb-ir-stereo-test.wav", in);

  // Mono mode: true stereo; the channels genuinely differ.
  EXPECT_GT(settledMaxChannelDiff(ml, mr, skip), 1e-3f) << "true-stereo IR should decorrelate";
  // Branched: dual mono, identical channels...
  EXPECT_LT(settledMaxChannelDiff(bl, br, skip), 1e-4f) << "branched lanes should stay dual mono";
  // ...whose left is the mono-mode left up to JUCE engine internals (the
  // mono and true-stereo convolvers differ ≈ -44 dB on the same kernel,
  // measured and inaudible), while the right audibly loses the IR's second
  // channel.
  EXPECT_LT(settledMaxChannelDiff(ml, bl, skip), 5e-3f);
  EXPECT_GT(settledMaxChannelDiff(mr, br, skip), 1e-3f);
}

// A rig has one branch and it does not move: a second "branch here" is
// rejected and changes nothing. To branch somewhere else, remove it first.
TEST(ChainBranchTest, ASecondBranchIsRejectedUntilTheFirstIsRemoved) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-c"});

  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  EXPECT_FALSE(proc.setChainBranch("left", "blk-b"));
  EXPECT_FALSE(proc.setChainBranch("right", "blk-c"));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainHead"), (Ids{"blk-a"}));

  ASSERT_TRUE(proc.clearChainBranch());
  ASSERT_TRUE(proc.setChainBranch("right", "blk-c"));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-c"}));
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-a", "blk-b", "+", "+"}));
  }

  // The rejected calls left no undo step: set, clear, set.
  ASSERT_TRUE(proc.undoChain());
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainHead"), (Ids{"blk-a"}));
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.getChainState(-1)["branch"].isObject());
}

// The branch is the boundary between the head and the chains, tied to no
// block: blocks move across it both ways, removing a block never removes
// the branch, and an emptied head keeps one slot.
TEST(ChainBranchTest, BlocksMoveAcrossTheBranchAndNoEditRemovesIt) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));

  // Out of the head into a chain, a chain block into the head, and back.
  ASSERT_TRUE(proc.moveBlockToChain("blk-b", "head", 1));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainHead"), (Ids{"blk-a", "blk-b"}));
  ASSERT_TRUE(proc.moveBlockToChain("blk-a", "right", 0));
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-b"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-a", "blk-r", "+", "+"}));
  }

  // The head's last block removed: the branch stays, on one empty slot, and
  // undo brings the block back.
  ASSERT_TRUE(proc.removeChainBlock("blk-b"));
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"+"}));
  }
  ASSERT_TRUE(proc.undoChain());
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainHead"), (Ids{"blk-b"}));

  // Unbranched, the head is not a lane.
  ASSERT_TRUE(proc.clearChainBranch());
  EXPECT_FALSE(proc.moveBlockToChain("blk-a", "head", 0));
}

// Removing the branch from a head the user emptied returns nothing: the
// home chain does not gain an empty slot at its front.
TEST(ChainBranchTest, AnEmptiedHeadReturnsNothing) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  ASSERT_TRUE(proc.moveBlockToChain("blk-a", "left", 0));
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chainHead"), (Ids{"+"}));

  ASSERT_TRUE(proc.clearChainBranch());
  EXPECT_EQ(laneOf(proc.getChainState(-1), "chain"), (Ids{"blk-a", "blk-b", "+", "+", "+"}));
}

// Undo and redo move blocks back between lanes with their engines: nothing
// reloads, so nothing can fail to reload offline and the edit is instant.
TEST(ChainBranchTest, UndoAndRedoKeepBlocksLoadedAcrossLanes) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(waitForChainLoaded(proc));

  const auto allLoaded = [&] {
    const juce::var state = proc.getChainState(-1);
    int tones = 0;
    for (const char* key : {"chainHead", "chain", "chainRight", "chainTail"})
      if (const auto* items = state[key].getArray())
        for (const auto& item : *items) {
          if (item["kind"].toString() == "insert")
            continue;
          ++tones;
          if (!static_cast<bool>(item["loaded"]) || static_cast<bool>(item["modelLoading"]))
            return false;
        }
    return tones == 3;
  };

  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));
  ASSERT_TRUE(proc.setChainMerge("left", "blk-b"));
  EXPECT_TRUE(allLoaded());
  for (int i = 0; i < 2; ++i) {
    ASSERT_TRUE(proc.undoChain());
    EXPECT_TRUE(allLoaded()) << "undo " << i << " rebuilt a block that only changed lane";
  }
  for (int i = 0; i < 2; ++i) {
    ASSERT_TRUE(proc.redoChain());
    EXPECT_TRUE(allLoaded()) << "redo " << i << " rebuilt a block that only changed lane";
  }
}

TEST(ChainBranchTest, StaysThroughSwapChainsAndMonoMode) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b"}, {"blk-r"});
  ASSERT_TRUE(proc.setChainBranch("left", "blk-a"));

  // The head is shared, so swapping the chains leaves it alone.
  ASSERT_TRUE(proc.swapChains());
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-r", "+", "+", "+"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-b", "+", "+", "+"}));
  }

  // Mono mode plays the head into the Left chain: the rig keeps its shape
  // and the routing cannot be changed from here.
  proc.setStereoMode(false);
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a"}));
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-r", "+", "+", "+"}));
    EXPECT_FALSE(proc.clearChainBranch());
  }

  // One chain has no second source to lose, so mono mode takes any feed...
  proc.setInputMode(TONE3000Processor::InputMode::Stereo);
  EXPECT_EQ(proc.getInputMode(), TONE3000Processor::InputMode::Stereo);

  proc.setStereoMode(true);
  {
    const juce::var state = proc.getChainState(-1);
    ASSERT_TRUE(state["branch"].isObject());
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"blk-b", "+", "+", "+"}));
    // ...and stereo mode puts the branched rig back on its mono source.
    EXPECT_EQ(state["inputMode"].toString(), "left");
  }

  // The shared blocks go home with the chain they came from, wherever the
  // swap put it.
  ASSERT_TRUE(proc.clearChainBranch());
  const auto right = laneOf(proc.getChainState(-1), "chainRight");
  ASSERT_GE(right.size(), 2u);
  EXPECT_EQ((Ids(right.begin(), right.begin() + 2)), (Ids{"blk-a", "blk-b"}));
}

// The head holds exactly what is put in it; the chains after it carry the
// baseline of free slots, counted against the head's columns, and never
// less than one each.
TEST(ChainBranchTest, ChainsKeepTheBaselineBehindTheHead) {
  ChainTestProcessor proc;
  seedStereoChains(proc, {"blk-a", "blk-b", "blk-c", "blk-d", "blk-e", "blk-f"}, {});

  ASSERT_TRUE(proc.setChainBranch("left", "blk-b"));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"blk-a", "blk-b"}));
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"blk-c", "blk-d", "blk-e", "blk-f", "+"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"+", "+", "+"}));
  }

  // Branch here after a chain's last block: that chain is a dry path.
  ASSERT_TRUE(proc.clearChainBranch());
  ASSERT_TRUE(proc.setChainBranch("left", "blk-f"));
  {
    const juce::var state = proc.getChainState(-1);
    EXPECT_EQ(static_cast<int>(laneOf(state, "chainHead").size()), 6);
    EXPECT_EQ(laneOf(state, "chain"), (Ids{"+"}));
    EXPECT_EQ(laneOf(state, "chainRight"), (Ids{"+"}));
  }
}

TEST(ChainBranchTest, SurvivesStateSaveRestore) {
  juce::MemoryBlock state;
  {
    ChainTestProcessor a;
    seedStereoChains(a, {"blk-a", "blk-b"}, {"blk-r"});
    ASSERT_TRUE(a.setChainBranch("left", "blk-a"));
    a.getStateInformation(state);
  }

  ChainTestProcessor b;
  b.setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  const juce::var restored = b.getChainState(-1);
  EXPECT_TRUE(static_cast<bool>(restored["stereoEnabled"]));
  ASSERT_TRUE(restored["branch"].isObject());
  // The forced mono-source input mode rides the session state too.
  EXPECT_EQ(restored["inputMode"].toString(), "left");
  EXPECT_EQ(laneOf(restored, "chainHead"), (Ids{"blk-a"}));
  EXPECT_EQ(laneOf(restored, "chain"), (Ids{"blk-b", "+", "+", "+"}));
  EXPECT_EQ(laneOf(restored, "chainRight"), (Ids{"blk-r", "+", "+", "+"}));
}

TEST(ParallelAmpTest, MigratesWeightedAmpsAndKeepsSharedBlocks) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), blocks("ChainBlocks");
  snapshot.setProperty("parallelEnabled", true, nullptr);
  blocks.appendChild(makeIrBlockTree("pre", 1, 101), nullptr);
  for (int index = 0; index < 2; ++index) {
    auto amp = makeNamBlockTree("amp" + juce::String(index), index + 2, index + 102);
    amp.setProperty("parallelWeight", index == 0 ? 3.0f : 1.0f, nullptr);
    blocks.appendChild(amp, nullptr);
  }
  blocks.appendChild(makeIrBlockTree("post", 4, 104), nullptr);
  snapshot.appendChild(blocks, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  using E = ParallelEdit;
  ASSERT_TRUE(proc.editParallel({E::Move, E::tail, 0, "post", 0}));
  const auto state = proc.getChainState(-1);
  EXPECT_EQ(laneOf(state, "chainHead"), (Ids{"pre", "+"}));
  EXPECT_EQ(laneOf(state, "chain"), (Ids{"amp0", "+", "amp1", "+"}));
  EXPECT_EQ(laneOf(state, "chainTail"), (Ids{"post", "+"}));
  const auto& rows = *state["parallelLanes"].getArray();
  ASSERT_EQ(rows.size(), 2);
  EXPECT_FLOAT_EQ(static_cast<float>(rows[0]["pan"]), 0.5f);
  EXPECT_FLOAT_EQ(static_cast<float>(rows[0]["gain"]), 0.75f);
  EXPECT_FLOAT_EQ(static_cast<float>(rows[1]["gain"]), 0.25f);
  ASSERT_TRUE(proc.editParallel({E::Move, 0, 0, "amp1", 1}));
  ASSERT_TRUE(proc.editParallel({E::Gain, 0, 1}));
  const auto input = makeNoise(160 * kBlock, 233, 0.1f);
  const auto output = processStereo(proc, input).first;
  letAudioGoIdle();
  proc.setChainMode(ChainMode::Mono);
  const auto reference = processStereo(proc, input).first;
  EXPECT_LT(settledMaxChannelDiff(output, reference), 1e-4f);
}

TEST(ParallelAmpTest, PanKeepsCenterLevelAndFoldsToMono) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), blocks("ChainBlocks");
  blocks.appendChild(makeNamBlockTree("amp", 1, 100), nullptr);
  snapshot.appendChild(blocks, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  const auto input = makeNoise(160 * kBlock, 177, 0.1f);
  const auto reference = processStereo(proc, input).first;
  const std::vector<float> silence(input.size());
  ASSERT_GT(settledMaxChannelDiff(reference, silence), 0.001f);
  letAudioGoIdle();
  proc.setChainMode(ChainMode::Parallel);
  const auto center = processStereo(proc, input);
  EXPECT_LT(settledMaxChannelDiff(center.first, reference), 1e-4f);
  EXPECT_LT(settledMaxChannelDiff(center.second, reference), 1e-4f);
  auto hard = reference;
  for (auto& sample : hard) {
    sample *= std::sqrt(2.0f);
  }
  using E = ParallelEdit;
  ASSERT_TRUE(proc.editParallel({E::Pan, 0, 0}));
  const auto left = processStereo(proc, input);
  EXPECT_LT(settledMaxChannelDiff(left.first, hard), 1e-4f);
  EXPECT_LT(settledMaxChannelDiff(left.second, silence), 1e-5f);
  ASSERT_TRUE(proc.editParallel({E::Pan, 0, 1}));
  const auto right = processStereo(proc, input);
  EXPECT_LT(settledMaxChannelDiff(right.first, silence), 1e-5f);
  EXPECT_LT(settledMaxChannelDiff(right.second, hard), 1e-4f);

  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ChainTestProcessor mono;
  mono.setPlayConfigDetails(1, 1, kFs, kBlock);
  mono.prepareToPlay(kFs, kBlock);
  mono.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  ASSERT_TRUE(waitForChainLoaded(mono));
  const auto state = mono.getChainState(-1);
  EXPECT_FLOAT_EQ(static_cast<float>((*state["parallelLanes"].getArray())[0]["pan"]), 1.0f);
  auto output = input;
  juce::MidiBuffer midi;
  for (size_t offset = 0; offset < output.size(); offset += kBlock) {
    auto* samples = output.data() + offset;
    juce::AudioBuffer<float> buffer(&samples, 1, kBlock);
    mono.processBlock(buffer, midi);
  }
  EXPECT_LT(settledMaxChannelDiff(output, reference), 1e-4f);
}

TEST(ParallelAmpTest, ThreeAmpsWithIndependentCabsAndMixControls) {
  ChainTestProcessor proc;
  proc.setPlayConfigDetails(2, 2, kFs, kBlock);
  proc.prepareToPlay(kFs, kBlock);
  juce::ValueTree snapshot("ChainSnapshot"), blocks("ChainBlocks");
  for (int index = 0; index < 3; ++index) {
    blocks.appendChild(makeNamBlockTree("amp" + juce::String(index), index + 1, 100 + index),
                       nullptr);
    blocks.appendChild(makeIrBlockTree("cab" + juce::String(index), index + 4, 200 + index),
                       nullptr);
  }
  snapshot.appendChild(blocks, nullptr);
  proc.restoreFromTree(snapshot);
  ASSERT_TRUE(waitForChainLoaded(proc));
  proc.setChainMode(ChainMode::Parallel);
  ASSERT_TRUE(proc.undoChain());
  EXPECT_FALSE(proc.isParallelMode());
  ASSERT_TRUE(proc.redoChain());
  EXPECT_TRUE(proc.isParallelMode());
  EXPECT_FALSE(proc.isStereoMode());
  using E = ParallelEdit;
  ASSERT_TRUE(proc.editParallel({E::Add}));
  for (int index = 1; index <= 2; ++index) {
    ASSERT_TRUE(proc.editParallel({E::Move, index, 0, "amp" + std::to_string(index), 0}));
    ASSERT_TRUE(proc.editParallel({E::Move, index, 0, "cab" + std::to_string(index), 1}));
  }
  ASSERT_TRUE(proc.editParallel({E::Gain, 2, 0.5f}));
  const auto state = proc.getChainState(-1);
  const auto& rows = *state["parallelLanes"].getArray();
  ASSERT_EQ(rows.size(), 3);
  EXPECT_EQ(static_cast<float>(rows[0]["gain"]), 1);
  EXPECT_EQ(static_cast<float>(rows[1]["gain"]), 1);
  EXPECT_EQ(static_cast<float>(rows[2]["gain"]), 0.5f);

  juce::MemoryBlock saved;
  proc.getStateInformation(saved);
  ChainTestProcessor restored;
  restored.setPlayConfigDetails(2, 2, kFs, kBlock);
  restored.prepareToPlay(kFs, kBlock);
  restored.setStateInformation(saved.getData(), static_cast<int>(saved.getSize()));
  ASSERT_TRUE(waitForChainLoaded(restored));
  EXPECT_TRUE(restored.isParallelMode());
  const auto input = makeNoise(160 * kBlock, 177, 0.1f);
  const auto reference = runAmpIrSetup(false, "cab-ir-test.wav", input).first;
  auto expected = reference;
  for (auto& sample : expected) {
    sample *= 2.5f;
  }
  EXPECT_LT(settledMaxChannelDiff(processStereo(restored, input).first, expected), 1e-4f);
  ASSERT_TRUE(restored.editParallel({E::Pan, 0, 0}));
  ASSERT_TRUE(restored.editParallel({E::Pan, 2, 1}));
  const auto panned = processStereo(restored, input);
  auto expectedRight = reference;
  for (size_t sample = 0; sample < reference.size(); ++sample) {
    expected[sample] = reference[sample] * (1.0f + std::sqrt(2.0f));
    expectedRight[sample] *= 1.0f + std::sqrt(0.5f);
  }
  EXPECT_LT(settledMaxChannelDiff(panned.first, expected), 1e-4f);
  EXPECT_LT(settledMaxChannelDiff(panned.second, expectedRight), 1e-4f);
  ASSERT_TRUE(restored.editParallel({E::Pan, 0, 0.5f}));
  ASSERT_TRUE(restored.editParallel({E::Mute, 2, 1}));
  ASSERT_TRUE(restored.editParallel({E::Invert, 1, 1}));
  const std::vector<float> silence(input.size());
  EXPECT_LT(settledMaxChannelDiff(processStereo(restored, input).first, silence), 1e-5f);
  ASSERT_TRUE(restored.editParallel({E::Solo, 0, 1}));
  EXPECT_LT(settledMaxChannelDiff(processStereo(restored, input).first, reference), 1e-4f);
  ASSERT_TRUE(restored.editParallel({E::Gain, 0, 2}));
  ASSERT_TRUE(restored.editParallel({E::Limiter, 0, 1}));
  const auto limited = processStereo(restored, input).first;
  for (const auto sample : limited) {
    ASSERT_LE(std::abs(sample), 0.99001f);
  }
  letAudioGoIdle();
  ASSERT_TRUE(restored.editParallel({E::Duplicate, 0}));
  ASSERT_TRUE(waitForChainLoaded(restored));
  EXPECT_EQ(restored.getChainState(-1)["parallelLanes"].getArray()->size(), 4);
  ASSERT_TRUE(restored.editParallel({E::Remove, 1}));
  EXPECT_EQ(restored.getChainState(-1)["parallelLanes"].getArray()->size(), 3);
  ASSERT_TRUE(restored.undoChain());
  EXPECT_EQ(restored.getChainState(-1)["parallelLanes"].getArray()->size(), 4);
}

}  // namespace
