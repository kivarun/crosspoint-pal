#include "util/SlideshowFrameRun.h"

#include <Logging.h>
#include <esp_random.h>

#include <string>

#include "GfxRenderer.h"
#include "ToneLut.h"
#include "util/ImageOnlyRenderer.h"
#include "util/SlideshowFailureLog.h"
#include "util/SlideshowState.h"

namespace slideshow {

FrameRunOutcome runRetainedFrames(GfxRenderer& renderer, const ToneLut& tone, const Order order,
                                  int* failedAttemptsOut) {
  // Battery gating and terminal handling stay with the caller; this walk only
  // renders, re-arms and accounts. The candidate scan admits unrenderable
  // frames (extension-only filter), so a failing candidate is logged and the
  // walk advances; MAX_FRAME_ATTEMPTS bounds the spend per call, so a failing
  // run beyond the budget — or a directory whose every frame fails — leaves
  // the retained state cleared for the caller's static-sleep exit (no
  // wake-loop).
  RandomCycleState cycle = getRetainedCycle();
  std::string current = getRetainedPath();
  int failedAttempts = 0;
  FrameRunOutcome outcome = FrameRunOutcome::Exhausted;
  for (int failed = 0; failed < MAX_FRAME_ATTEMPTS; ++failed) {
    RandomCycleState cycleOut;
    const std::string next = imageonly::nextImageAfter(current, order, cycle, esp_random(), cycleOut);
    bool frameOk = false;
    FailStage stage = FailStage::Unknown;
    if (!next.empty()) {
      frameOk = imageonly::renderImageFile(renderer, next, tone, &stage);
      if (frameOk) {
        stage = FailStage::Arm;
        frameOk = arm(next, Mode::Sleep);
      }
    }
    // The canonical continuation contract at full battery; the battery gate
    // is the caller's, so the policy's own verdict decides here.
    if (sleepSlideshowOutcome(true, !next.empty(), frameOk) == ContinueOutcome::Continue) {
      // RTC-only cycle metadata update (no SD write); re-arming above preserves it.
      setRetainedCycle(cycleOut);
      outcome = FrameRunOutcome::FrameShown;
      break;
    }
    if (next.empty()) {
      outcome = FrameRunOutcome::NoNext;
      break;
    }
    // The seam logs the concrete failure stage (IMG tag); this line carries
    // the verdict with the full path into the RTC ring for post-wake analysis.
    LOG_ERR("SLD", "Slideshow frame failed: %s", next.c_str());
    // The failure diagnostics record the candidate for the caller's terminal
    // report (bounded to MAX_FRAME_ATTEMPTS by the collector).
    failure::noteFailedCandidate(next, stage);
    current = next;
    cycle = cycleOut;
    ++failedAttempts;
  }
  if (failedAttemptsOut) *failedAttemptsOut = failedAttempts;
  return outcome;
}

}  // namespace slideshow
