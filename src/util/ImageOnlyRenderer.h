#pragma once

#include <Bitmap.h>
#include <BoardConfig.h>
#include <Epub/converters/ImageToFramebufferDecoder.h>
#include <HalDisplay.h>
#include <ToneLut.h>

#include <string>
#include <vector>

#include "GfxRenderer.h"
#include "util/SlideshowFailureRecord.h"
#include "util/SlideshowPolicy.h"

// Shared slideshow rendering seam (Image Viewer slideshow and global sleep
// slideshow): ONE BMP/PNG/JPEG file rendered on the panel with an explicitly
// supplied tone LUT, using the ESTABLISHED SLEEP-IMAGE PRESENTATION POLICY —
// no chrome, no popup, no text, and NO post-presentation BW framebuffer
// rebuild (the interactive viewer's differential-UI preparation stays in
// BmpViewerActivity; the next content arrives with the next wake/frame
// paint). Both decode through the same Bitmap / PngToFramebufferConverter
// primitives — this module adds no second decoder and no third grayscale
// policy. The sleep-image transfer sequence has two conscious variants: this
// seam (no overlay compositing, gray mode parameterized — the image-only and
// slideshow presentations) and SleepActivity::renderBitmapSleepScreen() (the
// overlay-aware superset with the BW-frame keeper). SleepActivity imports the
// policy constants below; waveform and gray-mode changes belong here and must
// be mirrored deliberately in the activity's variant.
namespace imageonly {

// Center an image on the page (shared by every BMP render path).
void fitOnScreen(int imageW, int imageH, int pageW, int pageH, int* x, int* y);

// RenderConfig that fits a converter-decoded image into the screen: the scale
// is capped at 1x, the decoded rect uses the exact scaled dimensions and is
// centered. The single fit owner for the converter render paths (the JPEG
// viewer pipeline, the JPEG sleep-cover conversion and the JPEG sleep frames).
RenderConfig fitImageConfig(const ImageDimensions& dimensions, const GfxRenderer& renderer);

// The clean refresh a sleep-image presentation ends with: HALF on most
// panels, Metalio's full 0xF7 waveform (the two-partial 0xFC HALF leaves the
// prior frame visible there). One owner for the static sleep screens and the
// image-only presentation, so one board never mixes waveforms.
#if FREEINK_DEVICE_METALIO_EINK4
inline constexpr auto sleepCleanRefresh = HalDisplay::FULL_REFRESH;
#else
inline constexpr auto sleepCleanRefresh = HalDisplay::HALF_REFRESH;
#endif

// Metalio: the absolute gray paint has no base pass, so the prior screen
// shows through after the panel sits unpowered — clean with 0xF7 first. No-op
// elsewhere (see SleepActivity history #3944).
void cleanBeforeAbsoluteGray(GfxRenderer& renderer);

// Grayscale transfer mode STATIC sleep-image rendering uses: Direct when the
// panel supports it, Absolute otherwise. Callers of drawSleepBitmap() own the
// mode; slideshow frames always pass Absolute instead of this.
HalDisplay::GrayscaleMode sleepGrayscaleMode(const GfxRenderer& renderer);

// Decode a PNG into the framebuffer at its centered fit — no clear, no
// display, no text. False when the file cannot be read/decoded.
bool renderPngToFramebuffer(GfxRenderer& renderer, const std::string& path);

// The sleep-image presentation policy, the image-only/slideshow variant of
// SleepActivity::renderBitmapSleepScreen() (no overlay compositing, no BW
// framebuffer rebuild; the gray mode is the CALLER's policy): one drawBitmap
// pass into the
// cleared framebuffer, then the panel transfer the sleep pipeline uses —
// grayscale sources get the gray base + LSB/MSB plane transfers + the gray
// buffer (the gray base mode is the CALLER's policy: Direct, Absolute or the
// HALF-refresh fallback for panels without native gray support; the plane
// loop honors preserveBackground so overlay mode keeps its background bits),
// BW sources get the single-pass HALF_REFRESH transfer. hasGreyscale is the
// CALLER's source classification (the cover filter may deliberately downgrade
// a gray bitmap to BW). invertAfterDraw reproduces the cover screens'
// inverted-filter step between the draw and the base transfer. Deliberately
// NO BW framebuffer rebuild and no chrome afterward. Returns false when the
// bitmap could not be drawn (the HALF_REFRESH fallback transfer ran, as the
// sleep policy does).
bool drawSleepBitmap(GfxRenderer& renderer, const Bitmap& bitmap, const bool hasGreyscale,
                     const HalDisplay::GrayscaleMode grayscaleMode, const int x, const int y, const float cropX,
                     const float cropY, const bool preserveBackground, const bool invertAfterDraw);

// Render ONE BMP/PNG/JPEG file as a slideshow frame with the supplied tone
// LUT: centered/fit, the sleep-image presentation policy above, no button
// hints, no loading popup, no error text, no BW framebuffer rebuild. The
// PNG/JPEG converters have no tone hook, so the LUT applies to BMP sources
// only. False when the file cannot be opened, parsed or drawn — the caller
// owns the fallback (fail closed: no timer, repaint, or exit). stageOut
// (optional) reports WHERE the render failed (open/parse/decode/draw) for
// the slideshow failure diagnostics; Unknown when it could not be determined.
bool renderImageFile(GfxRenderer& renderer, const std::string& path, const ToneLut& tone,
                     slideshow::FailStage* stageOut = nullptr);

// Deterministic sorted list of the image files (BMP/PNG/JPEG) directly
// inside dirPath (slideshow frame semantics: hidden files skipped, natural
// sort). Empty when the directory cannot be opened.
std::vector<std::string> listImageFiles(const std::string& dirPath);

// The next slideshow frame after currentPath inside ITS directory. Forward
// and Reverse walk the sorted list (slideshow::indexAfterAdvance); Random
// advances its randomized exhaustive cycle (slideshow::randomCycleNext,
// adapted from CrossPoint upstream PR #3841 by @gkaindl): every available
// image is shown exactly once before the first repeat, and the walk position
// is the current image's index. cycle is the retained metadata IN/OUT —
// returned updated (pass-through for Forward/Reverse); the caller persists
// it, this module owns no persistence. randomValue is the CALLER's device-RNG
// value feeding a new cycle's increment. path is "" when the directory holds
// no candidate image.
std::string nextImageAfter(const std::string& currentPath, const slideshow::Order order,
                           const slideshow::RandomCycleState& cycle, const uint32_t randomValue,
                           slideshow::RandomCycleState& cycleOut);

// The first frame of the sleep-slideshow source under the fixed storage
// contract, under the persisted ORDER policy (slideshow::initialIndex):
// Forward opens the first sorted entry, Reverse the last, Random an
// arbitrary one. /.sleep scanned first, /sleep as the legacy fallback. ""
// when neither directory offers a candidate image (the caller fails closed:
// no timer).
std::string firstSleepSlideshowPath(const slideshow::Order order);

}  // namespace imageonly
