#pragma once

#include <cstdint>

#include "util/SlideshowPolicy.h"

class GfxRenderer;
struct ToneLut;

// Bounded continuation walk of the sleep slideshow's frame list (host-tested
// against the production seams in test/sleep_slideshow_frames/). The scan
// admits unrenderable frames (extension-only filter), so each wake advances
// past at most slideshow::MAX_FRAME_ATTEMPTS failing candidates; the caller
// gates on battery and owns the terminal handling (static sleep repaint, no
// next timer) plus the terminal failure report. Every failed candidate (its
// path and failure stage) is recorded into the failure diagnostics collector
// (slideshow::failure) for that report. Reads the retained path and
// randomized-cycle metadata through slideshow:: and persists both only on a
// successful re-arm.
namespace slideshow {

enum class FrameRunOutcome : uint8_t {
  FrameShown,  // a candidate rendered and re-armed; the retained cycle is persisted
  NoNext,      // the scan offered no next candidate (immediately or after skips)
  Exhausted,   // the failing-run budget ran out; retained state stays invalid
};

// Renders and re-arms at most MAX_FRAME_ATTEMPTS candidates starting after the
// retained frame. `failedAttemptsOut` (optional) receives the number of
// candidates that failed to render or re-arm this call.
FrameRunOutcome runRetainedFrames(GfxRenderer& renderer, const ToneLut& tone, const Order order,
                                  int* failedAttemptsOut = nullptr);

}  // namespace slideshow
