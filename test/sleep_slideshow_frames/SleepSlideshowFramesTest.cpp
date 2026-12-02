#include <FsHelpers.h>
#include <HalStorage.h>
#include <esp_random.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "GfxRenderer.h"
#include "util/ImageOnlyRenderer.h"
#include "util/SlideshowFailureLog.h"
#include "util/SlideshowFrameRun.h"
#include "util/SlideshowPolicy.h"
#include "util/SlideshowState.h"

// Host reproduction for the X4 Classic sleep-slideshow self-termination: one
// corrupt or unsupported frame among valid ones. The scan and the decode
// paths under test are the production ImageOnlyRenderer seams (FsHelpers +
// Bitmap + PNGdec + JPEGDEC); the HAL surfaces (storage, renderer, display)
// are the stubs in ./stubs.
//
// The continuation loop in runContinuation() mirrors SleepActivity's resume
// path step by step; if the activity loop changes, update this mirror in the
// same commit.

// ---------------------------------------------------------------------------
// Stub HAL definitions: global objects that the production TUs reference
// through the extern declarations in HalDisplay.h / the Storage macro.
HalStorage HalStorage::instance;
HalDisplay display;
GfxRenderer gRenderer;
std::filesystem::path HalStorage::sandboxRoot;
bool HalStorage::failWrites = false;

bool HalStorage::openFileForRead(const char* /*module*/, const std::string& path, HalFile& file) {
  return file.open(path);
}

bool HalStorage::openFileForWrite(const char* /*module*/, const std::string& path, HalFile& file) {
  if (!file.open(path, true)) return false;
  return true;
}

bool HalStorage::remove(const char* path) { return std::filesystem::remove(path); }

HalFile HalStorage::open(const char* path, const int /*oflag*/) { return HalFile(path); }

bool HalStorage::writeFile(const char* path, const char* content) {
  if (failWrites) return false;
  std::filesystem::path target(path);
  const std::string_view view(path);
  if (!sandboxRoot.empty() && view.starts_with("/.crosspoint/")) {
    target = sandboxRoot / view.substr(1);  // strip the leading '/'
  }
  std::error_code ec;
  std::filesystem::create_directories(target.parent_path(), ec);
  std::ofstream out(target, std::ios::binary | std::ios::trunc);
  if (!out) return false;
  out.write(content, static_cast<std::streamsize>(strlen(content)));
  return out.good();
}

std::filesystem::path sandboxResolved(const char* path) {
  const std::string_view view(path);
  if (!HalStorage::sandboxRoot.empty() && view.starts_with("/.crosspoint/")) {
    return HalStorage::sandboxRoot / view.substr(1);
  }
  return std::filesystem::path(path);
}

bool HalStorage::exists(const char* path) {
  std::error_code ec;
  return std::filesystem::is_regular_file(sandboxResolved(path), ec);
}

bool HalStorage::readFileToString(const char* /*module*/, const std::string& path, const size_t cap, std::string& out) {
  out.clear();
  std::error_code ec;
  const auto size = std::filesystem::file_size(sandboxResolved(path.c_str()), ec);
  if (ec || size == 0 || size > cap) return false;
  std::ifstream in(sandboxResolved(path.c_str()), std::ios::binary);
  out.resize(static_cast<size_t>(size));
  in.read(out.data(), static_cast<std::streamsize>(size));
  return static_cast<size_t>(in.gcount()) == size;
}

HalFile::HalFile(const std::filesystem::path& path) {
  std::error_code ec;
  if (std::filesystem::is_directory(path, ec)) {
    directory_ = true;
    path_ = path;
    for (const auto& entry : std::filesystem::directory_iterator(path_)) entries_.push_back(entry);
    entryIndex_ = 0;
    name_ = path_.filename().string();
    return;
  }
  open(path);
}

bool HalFile::open(const std::filesystem::path& path, const bool write) {
  close();
  path_ = path;
  file_.reset(std::fopen(path.c_str(), write ? "wb" : "rb"));
  name_ = path.filename().string();
  return file_ != nullptr;
}

bool HalFile::close() {
  const bool was = bool(*this);
  file_.reset();
  directory_ = false;
  entries_.clear();
  entryIndex_ = 0;
  return was;
}

size_t HalFile::read(void* buffer, const size_t length) {
  return file_ ? std::fread(buffer, 1, length, file_.get()) : 0;
}

bool HalFile::seek(const uint32_t position) {
  return file_ ? std::fseek(file_.get(), static_cast<long>(position), SEEK_SET) == 0 : false;
}

HalFile HalFile::openNextFile() {
  if (!directory_ || entryIndex_ >= entries_.size()) {
    close();
    return HalFile();
  }
  const auto entry = entries_[entryIndex_++];
  HalFile next;
  next.file_.reset(std::fopen(entry.path().c_str(), "rb"));
  next.directory_ = std::filesystem::is_directory(entry.path());
  next.path_ = entry.path();
  next.name_ = entry.path().filename().string();
  return next;
}

void HalFile::getName(char* buffer, const size_t size) { snprintf(buffer, size, "%s", name_.c_str()); }

// ---------------------------------------------------------------------------
// File generation helpers (anonymous namespace).
namespace {

uint32_t crc32(const std::vector<uint8_t>& data, const size_t from, const size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = from; i < from + len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (~((crc & 1) - 1)));
  }
  return ~crc;
}

uint32_t adler32(const std::vector<uint8_t>& data, const size_t from, const size_t len) {
  uint32_t a = 1, b = 0;
  for (size_t i = from; i < from + len; ++i) {
    a = (a + data[i]) % 65521;
    b = (b + a) % 65521;
  }
  return (b << 16) | a;
}

void put32(std::vector<uint8_t>& out, const size_t at, const uint32_t v) {
  out[at] = static_cast<uint8_t>(v);
  out[at + 1] = static_cast<uint8_t>(v >> 8);
  out[at + 2] = static_cast<uint8_t>(v >> 16);
  out[at + 3] = static_cast<uint8_t>(v >> 24);
}

void append32(std::vector<uint8_t>& out, const uint32_t v) {
  const size_t at = out.size();
  out.resize(at + 4);
  put32(out, at, v);
}

// Minimal 1-bit grayscale PNG, decodable by the production PNGdec path: one
// stored (uncompressed) deflate block, no per-scanline filters.
std::vector<uint8_t> makeGrayPng(const int width, const int height, const uint8_t rowByte) {
  const size_t rowBytes = static_cast<size_t>(width + 7) / 8;
  std::vector<uint8_t> raw;
  for (int y = 0; y < height; ++y) {
    raw.push_back(0);  // filter type 0 (None)
    for (size_t x = 0; x < rowBytes; ++x) raw.push_back(rowByte);
  }

  std::vector<uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  const auto appendBigEndian = [&png](uint32_t v) {
    png.push_back(static_cast<uint8_t>(v >> 24));
    png.push_back(static_cast<uint8_t>(v >> 16));
    png.push_back(static_cast<uint8_t>(v >> 8));
    png.push_back(static_cast<uint8_t>(v));
  };
  // PNG chunks and integer fields are big-endian; append32 is the BMP's
  // little-endian helper.
  const auto appendChunk = [&png, &appendBigEndian](const std::vector<uint8_t>& typeAndBody) {
    appendBigEndian(static_cast<uint32_t>(typeAndBody.size() - 4));
    png.insert(png.end(), typeAndBody.begin(), typeAndBody.end());
    appendBigEndian(crc32(typeAndBody, 0, typeAndBody.size()));
  };

  // IHDR body: width, height, bit depth 1, color type 0 (grayscale).
  std::vector<uint8_t> ihdr{'I', 'H', 'D', 'R'};
  // PNG integers are big-endian; append32 is the BMP's little-endian helper.
  ihdr.push_back(static_cast<uint8_t>(width >> 24));
  ihdr.push_back(static_cast<uint8_t>(width >> 16));
  ihdr.push_back(static_cast<uint8_t>(width >> 8));
  ihdr.push_back(static_cast<uint8_t>(width));
  ihdr.push_back(static_cast<uint8_t>(height >> 24));
  ihdr.push_back(static_cast<uint8_t>(height >> 16));
  ihdr.push_back(static_cast<uint8_t>(height >> 8));
  ihdr.push_back(static_cast<uint8_t>(height));
  ihdr.push_back(1);                              // bit depth 1
  for (int i = 0; i < 4; ++i) ihdr.push_back(0);  // color/compression/filter/interlace
  appendChunk(ihdr);

  // IDAT body: zlib header + one stored deflate block + big-endian adler32.
  std::vector<uint8_t> idat;
  idat.push_back(0x78);
  idat.push_back(0x01);
  idat.push_back(0x01);  // BFINAL + BTYPE=00 (stored)
  const uint16_t len = static_cast<uint16_t>(raw.size());
  idat.push_back(static_cast<uint8_t>(len & 0xFF));
  idat.push_back(static_cast<uint8_t>(len >> 8));
  idat.push_back(static_cast<uint8_t>((~len) & 0xFF));
  idat.push_back(static_cast<uint8_t>((~len >> 8) & 0xFF));
  idat.insert(idat.end(), raw.begin(), raw.end());
  const uint32_t adler = adler32(raw, 0, raw.size());
  idat.push_back(static_cast<uint8_t>(adler >> 24));
  idat.push_back(static_cast<uint8_t>(adler >> 16));
  idat.push_back(static_cast<uint8_t>(adler >> 8));
  idat.push_back(static_cast<uint8_t>(adler));
  std::vector<uint8_t> idatChunk{'I', 'D', 'A', 'T'};
  idatChunk.insert(idatChunk.end(), idat.begin(), idat.end());
  appendChunk(idatChunk);

  appendBigEndian(0);  // IEND chunk length
  png.insert(png.end(), {'I', 'E', 'N', 'D'});
  appendBigEndian(crc32({'I', 'E', 'N', 'D'}, 0, 4));
  return png;
}

void writeFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

// 24bpp bottom-up BMP, top half black / bottom half white (same shape the
// BmpToBmp host test builds).
std::vector<uint8_t> makeBmp(const int width, const int height) {
  const int bits = 24;
  const size_t rowBytes = static_cast<size_t>((width * bits + 31) / 32 * 4);
  const uint32_t offset = 54;
  std::vector<uint8_t> b{'B', 'M'};
  append32(b, offset + static_cast<uint32_t>(rowBytes) * static_cast<uint32_t>(height));
  append32(b, 0);
  append32(b, offset);
  append32(b, 40);  // BITMAPINFOHEADER size
  append32(b, static_cast<uint32_t>(width));
  append32(b, static_cast<uint32_t>(height));
  b.insert(b.end(), {1, 0, static_cast<uint8_t>(bits), 0});
  for (int i = 0; i < 5; ++i) append32(b, 0);  // rest of the BITMAPINFOHEADER
  for (int y = 0; y < height; ++y) {
    for (size_t x = 0; x < rowBytes; ++x) b.push_back(y < height / 2 ? 0xFF : 0x00);
  }
  return b;
}

// The test drives the PRODUCTION bounded continuation
// (slideshow::runRetainedFrames) exactly as SleepActivity does: it arms the
// retained path and calls the component through the same stub seams the device
// uses. No loop logic is mirrored here; the component owns the algorithm.

struct ContinuationResult {
  bool continued = false;
  int failedAttempts = 0;
  std::string failReason;
};

ContinuationResult runContinuation(const std::string& retainedPath, const slideshow::Order order,
                                   const slideshow::RandomCycleState& /*retainedCycle*/) {
  ContinuationResult result;
  // SleepActivity::continueSlideshow() starts every continuation wake with a
  // fresh diagnostics pass; the mirror keeps that step.
  slideshow::failure::beginRun();
  slideshow::arm(retainedPath, slideshow::Mode::Sleep);
  const ToneLut tone;
  const auto outcome = slideshow::runRetainedFrames(gRenderer, tone, order, &result.failedAttempts);
  switch (outcome) {
    case slideshow::FrameRunOutcome::FrameShown:
      result.continued = true;
      break;
    case slideshow::FrameRunOutcome::NoNext:
      result.failReason = "no next image";
      break;
    case slideshow::FrameRunOutcome::Exhausted:
      result.failReason = "frame failed";
      break;
  }
  return result;
}

// ---------------------------------------------------------------------------
// Test directory fixture: retained slideshow paths must be absolute
// (SlideshowState validation), so the frames live under a host-absolute temp
// directory.

class SlideshowFrames : public ::testing::Test {
 protected:
  void SetUp() override {
    gRenderer.resetTestState();
    dir_ = std::filesystem::temp_directory_path() /
           ("slideshow-frames-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override {
    std::filesystem::remove_all(dir_);
    slideshow::clearRetainedState();
  }

  std::string pathOf(const char* name) const { return (dir_ / name).string(); }

  std::filesystem::path dir_;
};

// ---------------------------------------------------------------------------

// The confirmed vulnerability: the candidate scan filters by extension only,
// so an unrenderable frame sits in the list and gets selected for render.
TEST_F(SlideshowFrames, CandidateScanAcceptsCorruptFrames) {
  writeFile(dir_ / "good_frame.bmp", makeBmp(64, 64));
  writeFile(dir_ / "broken.bmp", {'B', 'M', 0, 0, 0, 11});  // truncated garbage

  const auto images = imageonly::listImageFiles(dir_.string());
  ASSERT_EQ(images.size(), 2u);
  ASSERT_EQ(images[0], "broken.bmp");
  ASSERT_EQ(images[1], "good_frame.bmp");

  slideshow::RandomCycleState cycleOut;
  const std::string next =
      imageonly::nextImageAfter(pathOf("good_frame.bmp"), slideshow::Order::Forward, {}, 0, cycleOut);
  EXPECT_EQ(next, pathOf("broken.bmp"));
}

// The corrupt frame really fails the production decode path; the valid BMP
// really renders. This is the reproduction of the "frame failed" branch.
TEST_F(SlideshowFrames, CorruptFrameFailsDecodeAndValidFrameRenders) {
  writeFile(dir_ / "broken.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "good.bmp", makeBmp(64, 64));

  const ToneLut tone;
  EXPECT_FALSE(imageonly::renderImageFile(gRenderer, pathOf("broken.bmp"), tone));
  EXPECT_TRUE(imageonly::renderImageFile(gRenderer, pathOf("good.bmp"), tone));
}

// A corrupt PNG (wrong header magic) fails the real PNGdec path; a valid PNG
// decodes.
TEST_F(SlideshowFrames, CorruptPngFailsRealDecoder) {
  writeFile(dir_ / "good.png", makeGrayPng(32, 32, 0xF0));
  writeFile(dir_ / "broken.png", {'n', 'o', 't', '-', 'a', '-', 'p', 'n', 'g', '.'});

  const ToneLut tone;
  EXPECT_TRUE(imageonly::renderImageFile(gRenderer, pathOf("good.png"), tone));
  EXPECT_FALSE(imageonly::renderImageFile(gRenderer, pathOf("broken.png"), tone));
}

// One corrupt frame is skipped (bounded), the slideshow continues, and the
// first good frame after it is armed as the retained path.
TEST_F(SlideshowFrames, SingleCorruptFrameIsSkippedNotTerminal) {
  writeFile(dir_ / "a_good1.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b_broken.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "c_good2.bmp", makeBmp(64, 64));

  const auto result = runContinuation(pathOf("a_good1.bmp"), slideshow::Order::Forward, {});
  EXPECT_TRUE(result.continued);
  EXPECT_EQ(result.failedAttempts, 1);
  EXPECT_EQ(slideshow::getRetainedPath(), pathOf("c_good2.bmp"));
}

TEST_F(SlideshowFrames, UnsupportedPngBetweenValidFramesIsSkipped) {
  writeFile(dir_ / "a_good1.png", makeGrayPng(32, 32, 0xF0));
  writeFile(dir_ / "b_broken.png", {'n', 'o', 't', '-', 'a', '-', 'p', 'n', 'g', '.'});
  writeFile(dir_ / "c_good2.png", makeGrayPng(32, 32, 0x0F));

  const auto result = runContinuation(pathOf("a_good1.png"), slideshow::Order::Forward, {});
  EXPECT_TRUE(result.continued);
  EXPECT_EQ(result.failedAttempts, 1);
}

TEST_F(SlideshowFrames, TwoConsecutiveCorruptFramesStayContinuable) {
  writeFile(dir_ / "a_good1.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b_broken1.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "c_broken2.png", {'n', 'o', 't', '-', 'a', '-', 'p', 'n', 'g', '.'});
  writeFile(dir_ / "d_good2.bmp", makeBmp(64, 64));

  const auto result = runContinuation(pathOf("a_good1.bmp"), slideshow::Order::Forward, {});
  EXPECT_TRUE(result.continued);
  EXPECT_EQ(result.failedAttempts, 2);
}

// --- Random order over slideshow::runRetainedFrames -------------------------
// The stub esp_random() is deterministic (42), so the production LCG walk is
// fully predictable: the modulus for a 3- (and 4-) image directory is 4, the
// fresh-cycle increment from 42 is 1, and the walk steps (5*x + inc) mod 4 —
// (x + 1) mod 4 — skipping the on-screen frame and out-of-range states.

// A corrupt frame in the random cycle is skipped and the retained path/cycle
// match the candidates actually walked: the failed pick consumes one LCG
// position, and the successful re-arm persists its step's cycle state.
TEST_F(SlideshowFrames, RandomOrderSkipsCorruptFrameAndTracksWalkedState) {
  writeFile(dir_ / "a_good.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b_broken.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "c_good.bmp", makeBmp(64, 64));

  // A fresh cycle over the 3-image directory (the production reset itself).
  slideshow::arm(pathOf("a_good.bmp"), slideshow::Mode::Sleep);
  slideshow::setRetainedCycle(slideshow::randomCycleReset(42, 3));

  const ToneLut tone;
  const auto outcome = slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random);
  ASSERT_EQ(outcome, slideshow::FrameRunOutcome::FrameShown);
  // Walk: a_good(0) -> LCG step 1 = b_broken (fails, one LCG position used)
  // -> step 2 = c_good (renders and re-arms).
  EXPECT_EQ(slideshow::getRetainedPath(), pathOf("c_good.bmp"));
  const auto cycle = slideshow::getRetainedCycle();
  EXPECT_EQ(cycle.total, 3);
  EXPECT_EQ(cycle.remaining, 0);  // the walk consumed the last pick
  EXPECT_EQ(cycle.increment, 1);
  // The component must not touch the caller's sleep handoff: SleepActivity
  // owns SleepRequest::Continue.
  EXPECT_EQ(slideshow::takeSleepRequest(), slideshow::SleepRequest::None);
}

// Random order keeps the cycle state between two consecutive calls: the first
// call consumes its cycle to the last pick, the second starts a FRESH cycle
// (fresh increment state, reset remaining) instead of riding the exhausted
// one, and both calls' retained paths match the walked candidates.
TEST_F(SlideshowFrames, RandomOrderPersistsCycleStateAcrossCalls) {
  writeFile(dir_ / "a_good.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b_broken.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "c_good.bmp", makeBmp(64, 64));
  slideshow::arm(pathOf("a_good.bmp"), slideshow::Mode::Sleep);
  slideshow::setRetainedCycle(slideshow::randomCycleReset(42, 3));

  const ToneLut tone;
  ASSERT_EQ(slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random),
            slideshow::FrameRunOutcome::FrameShown);
  EXPECT_EQ(slideshow::getRetainedPath(), pathOf("c_good.bmp"));

  // Second call: the retained cycle is exhausted (remaining == 0), the walk
  // therefore resets from c_good(2): LCG 2->3(out of range)->0 = a_good.
  const auto outcome2 = slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random);
  EXPECT_EQ(outcome2, slideshow::FrameRunOutcome::FrameShown);
  EXPECT_EQ(slideshow::getRetainedPath(), pathOf("a_good.bmp"));
  const auto cycle2 = slideshow::getRetainedCycle();
  EXPECT_EQ(cycle2.total, 3);
  EXPECT_EQ(cycle2.remaining, 1);  // one pick left in the FRESH cycle
  EXPECT_EQ(cycle2.increment, 1);
  EXPECT_EQ(slideshow::takeSleepRequest(), slideshow::SleepRequest::None);
}

// Random order across a run of broken frames exhausts the bounded budget:
// Exhausted with exactly MAX_FRAME_ATTEMPTS failed candidates, retained state
// left invalid (no next timer), the sleep handoff untouched by the component,
// and — after the canonical terminal decision — no re-arm, so the caller's
// next wake routes to Start/StaticSleep, never a re-show.
TEST_F(SlideshowFrames, RandomOrderExhaustsBudgetOnBrokenRun) {
  for (const auto& name : {"b_broken1.bmp", "c_broken2.bmp", "d_broken3.bmp"}) {
    writeFile(dir_ / name, {'B', 'M', 0, 0, 0, 11});
  }
  writeFile(dir_ / "a_good.bmp", makeBmp(64, 64));
  slideshow::arm(pathOf("a_good.bmp"), slideshow::Mode::Sleep);
  slideshow::setRetainedCycle(slideshow::randomCycleReset(42, 4));

  int failedAttempts = -1;
  const ToneLut tone;
  const auto outcome = slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random, &failedAttempts);
  EXPECT_EQ(outcome, slideshow::FrameRunOutcome::Exhausted);
  EXPECT_EQ(failedAttempts, slideshow::MAX_FRAME_ATTEMPTS);
  // The walk went a_good(0)->1->2->3 (b/c/d, all broken): the good frame was
  // reachable only from position 3, beyond the budget. Failed candidates are
  // never re-armed (frameOk short-circuits before arm()), so the retained
  // state still holds the LAST SHOWN frame — advancing it is not the
  // component's business; the canonical terminal clear is the caller's.
  EXPECT_EQ(slideshow::getRetainedPath(), pathOf("a_good.bmp"));
  EXPECT_TRUE(slideshow::hasValidRetainedState());
  EXPECT_EQ(slideshow::takeSleepRequest(), slideshow::SleepRequest::None);

  // The caller's canonical terminal decision (endSlideshowToStaticSleep):
  // clear the retained state, no next timer. After it, a walk cannot re-show
  // anything and the component still leaves the sleep handoff untouched.
  slideshow::clearRetainedState();
  const auto outcomeAfter = slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random, &failedAttempts);
  EXPECT_EQ(outcomeAfter, slideshow::FrameRunOutcome::NoNext);
  EXPECT_FALSE(slideshow::hasValidRetainedState());
  EXPECT_EQ(slideshow::takeSleepRequest(), slideshow::SleepRequest::None);
}

// Same-bound guarantee for a random cycle over a directory where EVERY frame
// is broken: the single-image cycle repeats the one candidate, the budget
// bounds the attempts, and the exit is Exhausted with nothing re-armed.
TEST_F(SlideshowFrames, RandomOrderAllBrokenSingleCandidateEndsWithinBudget) {
  writeFile(dir_ / "only_broken.bmp", {'B', 'M', 0, 0, 0, 11});
  slideshow::arm(pathOf("only_broken.bmp"), slideshow::Mode::Sleep);
  slideshow::setRetainedCycle(slideshow::randomCycleReset(42, 1));

  int failedAttempts = -1;
  const ToneLut tone;
  const auto outcome = slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random, &failedAttempts);
  EXPECT_EQ(outcome, slideshow::FrameRunOutcome::Exhausted);
  EXPECT_EQ(failedAttempts, slideshow::MAX_FRAME_ATTEMPTS);
  // The single candidate is repeated internally but never re-armed: the
  // retained state stays on the armed (unshown) path, the sleep handoff is
  // untouched — the component cannot wake-loop by itself.
  EXPECT_EQ(slideshow::getRetainedPath(), pathOf("only_broken.bmp"));
  EXPECT_TRUE(slideshow::hasValidRetainedState());
  EXPECT_EQ(slideshow::takeSleepRequest(), slideshow::SleepRequest::None);

  // After the caller's canonical terminal clear, nothing can be re-shown.
  slideshow::clearRetainedState();
  const auto outcomeAfter = slideshow::runRetainedFrames(gRenderer, tone, slideshow::Order::Random, &failedAttempts);
  EXPECT_EQ(outcomeAfter, slideshow::FrameRunOutcome::NoNext);
  EXPECT_EQ(slideshow::takeSleepRequest(), slideshow::SleepRequest::None);
}

// No wake-loop: with more consecutive broken frames than the bound allows,
// the sequence terminates after exactly MAX_FRAME_ATTEMPTS failed decodes —
// even though good frames exist further in the list. The next session's
// Start re-scans; the slideshow never wake-loops on the same broken run.
TEST_F(SlideshowFrames, FullyBrokenRunTerminatesWithinBound) {
  writeFile(dir_ / "a_good1.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b_broken1.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "c_broken2.png", {'n', 'o', 't', '-', 'a', '-', 'p', 'n', 'g', '.'});
  writeFile(dir_ / "d_broken3.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "e_good2.bmp", makeBmp(64, 64));

  const auto result = runContinuation(pathOf("a_good1.bmp"), slideshow::Order::Forward, {});
  EXPECT_FALSE(result.continued);
  EXPECT_EQ(result.failedAttempts, slideshow::MAX_FRAME_ATTEMPTS);
  EXPECT_EQ(result.failReason, "frame failed");
}

TEST_F(SlideshowFrames, SixBrokenFramesTerminateWithinBound) {
  for (int i = 1; i <= 7; ++i) writeFile(dir_ / ("broken" + std::to_string(i) + ".bmp"), {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "good1.bmp", makeBmp(64, 64));

  const auto result = runContinuation(pathOf("broken1.bmp"), slideshow::Order::Forward, {});
  EXPECT_FALSE(result.continued);
  EXPECT_EQ(result.failedAttempts, slideshow::MAX_FRAME_ATTEMPTS);
  EXPECT_EQ(result.failReason, "frame failed");
}

// B: a failed grayscale base transfer must REPORT failure and leave the
// renderer resting in BW (failure must not read as a shown frame).
TEST_F(SlideshowFrames, FailedGrayBaseReportsFailureAndRestoresBw) {
  writeFile(dir_ / "a_gray.bmp", makeBmp(64, 64));  // 24bpp -> hasGreyscale == true
  gRenderer.setGraySupported(true);                 // nativeGray branch with the Absolute base
  const ToneLut tone;
  gRenderer.displayBaseOk_ = false;
  EXPECT_FALSE(imageonly::renderImageFile(gRenderer, pathOf("a_gray.bmp"), tone));
  EXPECT_EQ(gRenderer.modes_.back(), GfxRenderer::BW);
  gRenderer.displayBaseOk_ = true;
  gRenderer.setGraySupported(false);
}

// B: an incomplete grayscale plane pass must REPORT failure too — the panel
// may already show a partial image, so the caller has to treat it as failed;
// the renderer still ends resting in BW.
TEST_F(SlideshowFrames, IncompleteGrayPlanesReportFailureAndRestoreBw) {
  writeFile(dir_ / "a_gray.bmp", makeBmp(64, 64));
  gRenderer.setGraySupported(true);
  const ToneLut tone;
  gRenderer.failOnDrawIndex_ = 1;  // the MSB plane's drawBitmap fails
  EXPECT_FALSE(imageonly::renderImageFile(gRenderer, pathOf("a_gray.bmp"), tone));
  EXPECT_EQ(gRenderer.modes_.back(), GfxRenderer::BW);
  gRenderer.failOnDrawIndex_ = -1;
  gRenderer.setGraySupported(false);
}

// arm() rejection is a bounded failed frame too: the pure predicate refuses
// over-long paths, and a rejected arm leaves no valid retained state.
TEST_F(SlideshowFrames, ArmRejectionLeavesNoRetainedState) {
  EXPECT_FALSE(slideshow::armInputValid(std::string(sizeof(slideshow::SlideshowState::path), 'x')));
  EXPECT_TRUE(slideshow::armInputValid(pathOf("ok.bmp")));
  EXPECT_TRUE(slideshow::arm(pathOf("ok.bmp"), slideshow::Mode::Sleep));
  EXPECT_TRUE(slideshow::hasValidRetainedState());
  EXPECT_FALSE(slideshow::arm(std::string(sizeof(slideshow::SlideshowState::path), 'x'), slideshow::Mode::Sleep));
  EXPECT_FALSE(slideshow::hasValidRetainedState());
}

// ---------------------------------------------------------------------------
// Terminal slideshow failure diagnostics (SlideshowFailureRecord/.cpp pure
// core plus the SlideshowFailureLog device writers over the stub HAL: RTC is
// ordinary BSS here and storage is FILE-backed).

const std::string& sandboxReportPath() {
  static const std::string relative = ".crosspoint/slideshow_failure.log";
  return relative;
}

std::filesystem::path sandboxReportFile(const std::filesystem::path& root) { return root / sandboxReportPath(); }

std::string readSandboxReport(const std::filesystem::path& root) {
  std::ifstream in(sandboxReportFile(root), std::ios::binary);
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

// The SleepActivity commit site's fixed context (order/interval/battery/usb
// parameters arrive at slideshow::failure::commitTerminal verbatim).
void commitTerminal(const slideshow::FailReason reason, const std::string& lastShown, const int battery = 34,
                    const bool usb = false) {
  slideshow::failure::commitTerminal(reason, lastShown, /*orderIndex=*/2, /*intervalIndex=*/1,
                                     static_cast<int8_t>(battery), usb);
}

class SlideshowFailureDiag : public ::testing::Test {
 protected:
  void SetUp() override {
    gRenderer.resetTestState();
    HalStorage::failWrites = false;
    slideshow::failure::clearTerminalRecord();
    dir_ = std::filesystem::temp_directory_path() /
           ("slideshow-faildiag-" + std::to_string(reinterpret_cast<uintptr_t>(this)));
    std::filesystem::create_directories(dir_);
    HalStorage::sandboxRoot = dir_;
  }
  void TearDown() override {
    HalStorage::sandboxRoot.clear();
    HalStorage::failWrites = false;
    std::filesystem::remove_all(dir_);
    slideshow::clearRetainedState();
    slideshow::failure::beginRun();
    slideshow::failure::clearTerminalRecord();
  }

  std::string pathOf(const char* name) const { return (dir_ / name).string(); }

  std::filesystem::path dir_;
};

TEST_F(SlideshowFailureDiag, ThreeFailedFramesProduceFullTerminalReport) {
  writeFile(dir_ / "1_good.bmp", makeBmp(64, 64));
  for (const auto& name : {"2_broken1.bmp", "3_broken2.bmp", "4_broken3.bmp"}) {
    writeFile(dir_ / name, {'B', 'M', 0, 0, 0, 11});
  }

  const auto result = runContinuation(pathOf("1_good.bmp"), slideshow::Order::Forward, {});
  EXPECT_FALSE(result.continued);
  EXPECT_EQ(result.failedAttempts, slideshow::MAX_FRAME_ATTEMPTS);

  commitTerminal(slideshow::FailReason::FrameFailed, pathOf("1_good.bmp"));

  const std::string report = readSandboxReport(dir_);
  EXPECT_NE(report.find("reason: frame failed"), std::string::npos);
  EXPECT_NE(report.find("stage: parse"), std::string::npos);
  EXPECT_NE(report.find("last shown: " + pathOf("1_good.bmp")), std::string::npos);
  EXPECT_NE(report.find("2_broken1.bmp"), std::string::npos);
  EXPECT_NE(report.find("3_broken2.bmp"), std::string::npos);
  EXPECT_NE(report.find("4_broken3.bmp"), std::string::npos);
  EXPECT_NE(report.find("order: random"), std::string::npos);
  EXPECT_NE(report.find("interval: 5 min"), std::string::npos);
  EXPECT_NE(report.find("battery: 34%"), std::string::npos);
  EXPECT_NE(report.find("usb: no"), std::string::npos);
  // No guessed reason and no invented stage: report exactly what went wrong.
  EXPECT_EQ(report.find("reason: unknown"), std::string::npos);
  EXPECT_EQ(report.find("stage: unknown"), std::string::npos);

  // The same verdict reached the RTC record (the SD-independent copy), with
  // the same event id, and the SD report is recognized as CURRENT.
  ASSERT_TRUE(slideshow::failure::hasTerminalRecord());
  const std::string rtcDump = slideshow::failure::readTerminalReport();
  EXPECT_NE(rtcDump.find("reason: frame failed"), std::string::npos);
  EXPECT_NE(rtcDump.find("stage: parse"), std::string::npos);
  EXPECT_NE(rtcDump.find("1_good.bmp"), std::string::npos);
  uint32_t rtcSeq = 0;
  ASSERT_TRUE(slideshow::parseReportEventSeq(rtcDump, rtcSeq));
  EXPECT_GT(rtcSeq, 0u);
  uint32_t sdSeq = 0;
  ASSERT_TRUE(slideshow::parseReportEventSeq(report, sdSeq));
  EXPECT_EQ(sdSeq, rtcSeq);
  const std::string commandAnswer = slideshow::failure::diagnosticReport();
  EXPECT_NE(commandAnswer.find("sd-log=current"), std::string::npos);
  // All three candidate tails and their stages arrive from the RTC record.
  EXPECT_NE(rtcDump.find("2_broken1.bmp"), std::string::npos);
  EXPECT_NE(rtcDump.find("3_broken2.bmp"), std::string::npos);
  EXPECT_NE(rtcDump.find("4_broken3.bmp"), std::string::npos);
  EXPECT_NE(rtcDump.find("(parse) (tail)"), std::string::npos);
}

TEST_F(SlideshowFailureDiag, SuccessfulContinuationWritesNoTerminalReport) {
  writeFile(dir_ / "a_good1.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b_broken.bmp", {'B', 'M', 0, 0, 0, 11});
  writeFile(dir_ / "c_good2.bmp", makeBmp(64, 64));

  const auto result = runContinuation(pathOf("a_good1.bmp"), slideshow::Order::Forward, {});
  EXPECT_TRUE(result.continued);

  // The continuation managed the bad frame internally; no terminal commit may
  // have happened (no SD report, no RTC record).
  EXPECT_FALSE(std::filesystem::exists(sandboxReportFile(dir_)));
  EXPECT_FALSE(slideshow::failure::hasTerminalRecord());
}

TEST_F(SlideshowFailureDiag, MissingImageDirectoryReportsNoNext) {
  const auto result = runContinuation(pathOf("missing_dir/frame.bmp"), slideshow::Order::Forward, {});
  EXPECT_FALSE(result.continued);
  EXPECT_EQ(result.failReason, "no next image");

  commitTerminal(slideshow::FailReason::NoNextImage, pathOf("missing_dir/frame.bmp"));

  const std::string report = readSandboxReport(dir_);
  EXPECT_NE(report.find("reason: no next image"), std::string::npos);
  EXPECT_NE(report.find("failed frames:\n  none"), std::string::npos);
}

TEST_F(SlideshowFailureDiag, FirstFrameFailureCarriesStageAndNoLastShown) {
  const std::string broken = pathOf("broken.bmp");
  writeFile(dir_ / "broken.bmp", {'B', 'M', 0, 0, 0, 11});

  // Mirror of SleepActivity::renderSlideshowSleepScreen()'s start failure.
  slideshow::failure::beginRun();
  slideshow::FailStage stage = slideshow::FailStage::Unknown;
  ASSERT_FALSE(imageonly::renderImageFile(gRenderer, broken, ToneLut{}, &stage));
  ASSERT_EQ(stage, slideshow::FailStage::Parse);
  slideshow::failure::noteFailedCandidate(broken, stage);
  commitTerminal(slideshow::FailReason::FirstFrameFailed, "");

  const std::string report = readSandboxReport(dir_);
  EXPECT_NE(report.find("reason: first frame failed"), std::string::npos);
  EXPECT_NE(report.find("stage: parse"), std::string::npos);
  EXPECT_NE(report.find("last shown: none"), std::string::npos);
  EXPECT_NE(report.find("broken.bmp (parse) (tail)"), std::string::npos);
}

// RTC round-trip of EVERY candidate slot: path tail AND stage, including the
// third slot whose stage bits sit past the first byte of the packed field.
TEST_F(SlideshowFailureDiag, RtcRoundTripCarriesEveryCandidateStage) {
  slideshow::SlideshowAttempt attempt;
  attempt.eventSeq = 7;
  attempt.reason = slideshow::FailReason::FrameFailed;
  attempt.stage = slideshow::FailStage::Arm;
  attempt.failed[0] = "/sleep/a.bmp";
  attempt.failedStage[0] = slideshow::FailStage::Open;
  attempt.failed[1] = "/sleep/b.png";
  attempt.failedStage[1] = slideshow::FailStage::Decode;
  attempt.failed[2] = "/sleep/" + std::string(80, 'z') + "/keep_me_third.bmp";
  attempt.failedStage[2] = slideshow::FailStage::Arm;
  attempt.failedCount = 3;

  slideshow::SlideshowFailureRtc record{};
  slideshow::encodeFailureRtc(attempt, attempt.eventSeq, "1.0.0", record);
  slideshow::SlideshowAttempt decoded;
  ASSERT_TRUE(slideshow::decodeFailureRtc(record, decoded));
  EXPECT_EQ(decoded.eventSeq, 7u);
  EXPECT_EQ(decoded.failedCount, 3u);
  EXPECT_EQ(decoded.failedStage[0], slideshow::FailStage::Open);
  EXPECT_EQ(decoded.failedStage[1], slideshow::FailStage::Decode);
  EXPECT_EQ(decoded.failedStage[2], slideshow::FailStage::Arm);
  EXPECT_EQ(decoded.stage, slideshow::FailStage::Arm);
  // Candidate 0/1 survive verbatim; candidate 2 keeps its 47-char tail with
  // the file name at the end.
  EXPECT_EQ(decoded.failed[0], attempt.failed[0]);
  EXPECT_EQ(decoded.failed[1], attempt.failed[1]);
  EXPECT_EQ(decoded.failed[2],
            attempt.failed[2].substr(attempt.failed[2].size() - (slideshow::FAILURE_RTC_PATH_TAIL - 1)));
  EXPECT_TRUE(decoded.failed[2].ends_with("keep_me_third.bmp"));
}

TEST_F(SlideshowFailureDiag, BatteryCutoffReportCarriesPowerContext) {
  commitTerminal(slideshow::FailReason::BatteryCutoff, pathOf("cover.bmp"), /*battery=*/3, /*usb=*/false);

  const std::string report = readSandboxReport(dir_);
  EXPECT_NE(report.find("reason: battery cutoff"), std::string::npos);
  EXPECT_NE(report.find("battery: 3%"), std::string::npos);
  EXPECT_NE(report.find("usb: no"), std::string::npos);

  commitTerminal(slideshow::FailReason::BatteryCutoff, pathOf("cover.bmp"), /*battery=*/12, /*usb=*/true);
  EXPECT_NE(readSandboxReport(dir_).find("usb: yes"), std::string::npos);
}

TEST_F(SlideshowFailureDiag, SdWriteFailureKeepsRtcRecordOnly) {
  HalStorage::failWrites = true;  // SD reports are impossible
  commitTerminal(slideshow::FailReason::FrameFailed, pathOf("frame.bmp"));

  EXPECT_FALSE(std::filesystem::exists(sandboxReportFile(dir_)));
  ASSERT_TRUE(slideshow::failure::hasTerminalRecord());
  const std::string rtcDump = slideshow::failure::readTerminalReport();
  EXPECT_NE(rtcDump.find("reason: frame failed"), std::string::npos);
  EXPECT_NE(rtcDump.find("frame.bmp"), std::string::npos);
  // With no report file at all the answer says ABSENT — a missing file is
  // never claimed to carry the current event.
  const std::string commandAnswer = slideshow::failure::diagnosticReport();
  EXPECT_NE(commandAnswer.find("sd-log=absent"), std::string::npos);
}

// [R2] An OLD report left on the SD card must not read as the current event
// when the newer SD write failed: the event ids differ.
TEST_F(SlideshowFailureDiag, StaleSdReportIsNotClaimedCurrent) {
  writeFile(dir_ / "a_good.bmp", makeBmp(64, 64));
  for (const auto& name : {"b_broken1.bmp", "c_broken2.bmp", "d_broken3.bmp"}) {
    writeFile(dir_ / name, {'B', 'M', 0, 0, 0, 11});
  }

  // Event 1 lands on the SD card.
  const auto first = runContinuation(pathOf("a_good.bmp"), slideshow::Order::Forward, {});
  ASSERT_FALSE(first.continued);
  commitTerminal(slideshow::FailReason::FrameFailed, pathOf("a_good.bmp"));
  const std::string firstReport = readSandboxReport(dir_);
  uint32_t firstSeq = 0;
  ASSERT_TRUE(slideshow::parseReportEventSeq(firstReport, firstSeq));

  // Event 2 reaches only the RTC record (the SD write fails).
  slideshow::failure::beginRun();
  slideshow::clearRetainedState();
  slideshow::arm(pathOf("d_broken3.bmp"), slideshow::Mode::Sleep);
  HalStorage::failWrites = true;
  commitTerminal(slideshow::FailReason::FrameFailed, pathOf("d_broken3.bmp"));
  HalStorage::failWrites = false;

  ASSERT_TRUE(slideshow::failure::hasTerminalRecord());
  uint32_t secondSeq = 0;
  ASSERT_TRUE(slideshow::parseReportEventSeq(slideshow::failure::readTerminalReport(), secondSeq));
  EXPECT_NE(secondSeq, firstSeq);

  // The SD file still holds event 1 while the RTC says event 2: stale.
  const std::string commandAnswer = slideshow::failure::diagnosticReport();
  EXPECT_NE(commandAnswer.find("sd-log=stale"), std::string::npos);
  EXPECT_EQ(commandAnswer.find("sd-log=current"), std::string::npos);
}

// [R2] Sequence: two consecutive terminal events carry distinct ids.
TEST_F(SlideshowFailureDiag, TwoConsecutiveEventsCarryDistinctIds) {
  commitTerminal(slideshow::FailReason::NoNextImage, pathOf("one.bmp"));
  uint32_t firstSeq = 0;
  ASSERT_TRUE(slideshow::parseReportEventSeq(readSandboxReport(dir_), firstSeq));

  commitTerminal(slideshow::FailReason::BatteryCutoff, pathOf("two.bmp"));
  uint32_t secondSeq = 0;
  ASSERT_TRUE(slideshow::parseReportEventSeq(readSandboxReport(dir_), secondSeq));
  EXPECT_NE(secondSeq, firstSeq);
}

// [R2] A partial, empty or foreign SD report can never be confirmed current.
TEST_F(SlideshowFailureDiag, PartialOrCorruptSdReportIsUnreadable) {
  const auto reportFile = sandboxReportFile(dir_);
  std::filesystem::create_directories(reportFile.parent_path());
  const auto writeRaw = [&reportFile](const std::string& content) {
    std::ofstream out(reportFile, std::ios::binary | std::ios::trunc);
    out << content;
  };

  // Truncated in the middle of writing.
  writeRaw("CrossPoint slideshow failure report\nevent: 5\nreason: fra");
  EXPECT_EQ(slideshow::failure::classifySdReport(5), slideshow::failure::SdReportMatch::Unreadable);

  // Zero-byte report.
  writeRaw("");
  EXPECT_EQ(slideshow::failure::classifySdReport(5), slideshow::failure::SdReportMatch::Unreadable);

  // Foreign content with no event line at all.
  writeRaw("some other tool wrote this file\n");
  EXPECT_EQ(slideshow::failure::classifySdReport(5), slideshow::failure::SdReportMatch::Unreadable);

  // Absent stays distinct when the file is removed again.
  std::filesystem::remove(reportFile);
  EXPECT_EQ(slideshow::failure::classifySdReport(5), slideshow::failure::SdReportMatch::Absent);

  // A COMPLETE report whose event id matches classifies as current: only
  // damaged reports lose their meaning.
  slideshow::SlideshowAttempt attempt = {};
  attempt.reason = slideshow::FailReason::FrameFailed;
  attempt.eventSeq = 5;
  std::string complete;
  slideshow::formatFailureReport(attempt, "test", /*truncatedPaths=*/false, complete);
  writeRaw(complete);
  EXPECT_EQ(slideshow::failure::classifySdReport(5), slideshow::failure::SdReportMatch::Current);

  // No RTC record either: even a complete-looking report can never be
  // confirmed as current.
  slideshow::failure::clearTerminalRecord();
  const std::string commandAnswer = slideshow::failure::diagnosticReport();
  EXPECT_NE(commandAnswer.find("no terminal event recorded"), std::string::npos);
  EXPECT_NE(commandAnswer.find("sd-log=stale"), std::string::npos);
  EXPECT_EQ(commandAnswer.find("sd-log=current"), std::string::npos);
}

// [R2] Repeated SUCCESSFUL runs leave the last terminal report (RTC id and SD
// file) untouched — successful frames never write anything.
TEST_F(SlideshowFailureDiag, SuccessfulRunsDoNotTouchTheTerminalRecord) {
  commitTerminal(slideshow::FailReason::FrameFailed, "x.bmp");
  const std::string record = slideshow::failure::readTerminalReport();
  const std::string sd = readSandboxReport(dir_);

  writeFile(dir_ / "a.bmp", makeBmp(64, 64));
  writeFile(dir_ / "b.bmp", makeBmp(64, 64));
  for (int pass = 0; pass < 2; ++pass) {
    const auto result = runContinuation(pass == 0 ? pathOf("a.bmp") : pathOf("b.bmp"), slideshow::Order::Forward, {});
    ASSERT_TRUE(result.continued);
  }
  EXPECT_EQ(slideshow::failure::readTerminalReport(), record);
  EXPECT_EQ(readSandboxReport(dir_), sd);
}

// The RTC record must survive every ordinary wake (no boot path clears it)
// and a new run must not resurrect the old run's failed candidates.
TEST_F(SlideshowFailureDiag, TerminalRecordSurvivesOrdinaryWakeAndNewRun) {
  writeFile(dir_ / "a_good.bmp", makeBmp(64, 64));
  for (const auto& name : {"b_broken1.bmp", "c_broken2.bmp", "d_broken3.bmp"}) {
    writeFile(dir_ / name, {'B', 'M', 0, 0, 0, 11});
  }

  const auto result = runContinuation(pathOf("a_good.bmp"), slideshow::Order::Forward, {});
  ASSERT_FALSE(result.continued);
  commitTerminal(slideshow::FailReason::FrameFailed, pathOf("a_good.bmp"));
  ASSERT_TRUE(slideshow::failure::hasTerminalRecord());

  // An ordinary wake (HalSystem::begin() clears the panic log, NOT this
  // record) plus fresh run setup: the record persists.
  slideshow::failure::beginRun();
  ASSERT_TRUE(slideshow::failure::hasTerminalRecord());
  const std::string oldReport = slideshow::failure::readTerminalReport();
  EXPECT_NE(oldReport.find("battery: 34%"), std::string::npos);

  // A successful continuation does not touch the last terminal event.
  std::filesystem::rename(dir_ / "b_broken1.bmp", dir_ / "b_nowgood.bmp");
  writeFile(dir_ / "b_nowgood.bmp", makeBmp(64, 64));
  const auto continued = runContinuation(pathOf("d_broken3.bmp"), slideshow::Order::Forward, {});
  ASSERT_TRUE(continued.continued);
  EXPECT_TRUE(slideshow::failure::hasTerminalRecord());
  EXPECT_EQ(slideshow::failure::readTerminalReport(), oldReport);

  // The NEXT terminal event records only the new run's failure: the old
  // candidates are gone.
  commitTerminal(slideshow::FailReason::NoNextImage, "");
  const std::string newReport = readSandboxReport(dir_);
  EXPECT_NE(newReport.find("reason: no next image"), std::string::npos);
  EXPECT_NE(newReport.find("failed frames:\n  none"), std::string::npos);
  EXPECT_EQ(newReport.find("b_broken1.bmp"), std::string::npos);
}

// Cold-boot RTC_NOINIT garbage: every byte pattern that fails the magic (and
// the NUL checks) yields no record and no report.
TEST_F(SlideshowFailureDiag, ColdBootGarbageFailsValidation) {
  slideshow::SlideshowFailureRtc garbage;
  memset(&garbage, 0x55, sizeof(garbage));
  EXPECT_FALSE(slideshow::failureRtcValid(garbage));
  slideshow::SlideshowAttempt attempt;
  EXPECT_FALSE(slideshow::decodeFailureRtc(garbage, attempt));

  // A cleared record (clearTerminalRecord) behaves the same.
  EXPECT_FALSE(slideshow::failure::hasTerminalRecord());
  EXPECT_TRUE(slideshow::failure::readTerminalReport().empty());
}

// The RTC record keeps only path tails: a too-long path is cut from the LEFT
// (the file name survives) and still decodes.
TEST_F(SlideshowFailureDiag, LongPathsAreTruncatedToTheirTails) {
  slideshow::SlideshowAttempt attempt;
  attempt.reason = slideshow::FailReason::FrameFailed;
  attempt.stage = slideshow::FailStage::Decode;
  attempt.lastShown = "/sleep/" + std::string(80, 'x') + "/keep_me_last_shown.bmp";
  for (size_t i = 0; i < slideshow::SlideshowAttempt::kMaxFailedCandidates; ++i) {
    const char marker = i == 0 ? 'y' : (i == 1 ? 'z' : 'w');
    attempt.failed[i] = "/.sleep/" + std::string(80, marker) + "/keep_me_failed_" + std::to_string(i) + ".jpg";
    attempt.failedStage[i] = static_cast<slideshow::FailStage>(i + 1);  // Open/Parse/Decode
  }
  attempt.failedCount = slideshow::SlideshowAttempt::kMaxFailedCandidates;

  slideshow::SlideshowFailureRtc record{};
  slideshow::encodeFailureRtc(attempt, 3, "9.9.9-test", record);
  EXPECT_TRUE(slideshow::failureRtcValid(record));

  slideshow::SlideshowAttempt decoded;
  ASSERT_TRUE(slideshow::decodeFailureRtc(record, decoded));
  EXPECT_EQ(decoded.eventSeq, 3u);
  constexpr size_t tailLen = slideshow::FAILURE_RTC_PATH_TAIL - 1;
  EXPECT_EQ(strlen(record.lastShown), tailLen);
  // The tail keeps the file name and drops the long directory part.
  EXPECT_EQ(decoded.lastShown, attempt.lastShown.substr(attempt.lastShown.size() - tailLen));
  for (size_t i = 0; i < slideshow::SlideshowAttempt::kMaxFailedCandidates; ++i) {
    EXPECT_EQ(strlen(record.failed[i]), tailLen);
    EXPECT_EQ(decoded.failed[i], attempt.failed[i].substr(attempt.failed[i].size() - tailLen));
    ASSERT_TRUE(decoded.failed[i].ends_with("keep_me_failed_" + std::to_string(i) + ".jpg"));
    EXPECT_EQ(decoded.failedStage[i], static_cast<slideshow::FailStage>(i + 1));
  }
  EXPECT_STREQ(record.version, "9.9.9-test");
}

// An undeterminable cause stays "unknown" everywhere — never a guess.
TEST_F(SlideshowFailureDiag, UnknownReasonIsFormattedExplicitly) {
  slideshow::SlideshowAttempt attempt;
  attempt.reason = slideshow::FailReason::Unknown;
  attempt.stage = slideshow::FailStage::Unknown;
  std::string report;
  slideshow::formatFailureReport(attempt, "0.0.0", false, report);
  EXPECT_NE(report.find("reason: unknown"), std::string::npos);
  EXPECT_NE(report.find("stage: unknown"), std::string::npos);
  EXPECT_NE(report.find("battery: unknown"), std::string::npos);
  EXPECT_NE(report.find("event: "), std::string::npos);
}

// The event id must never be blocked: an overflow-shaped "event:" line is
// not a trustable id.
TEST(SlideshowFailureRecordPure, EventSeqParsing) {
  uint32_t seq = 0;
  EXPECT_TRUE(slideshow::parseReportEventSeq("CrossPoint slideshow failure report\nevent: 42\nversion: x\n", seq));
  EXPECT_EQ(seq, 42u);
  EXPECT_TRUE(slideshow::parseReportEventSeq("event: 7\nreason: frame failed\n", seq));
  EXPECT_EQ(seq, 7u);
  EXPECT_TRUE(slideshow::parseReportEventSeq("event: 3000000000\n", seq));
  EXPECT_EQ(seq, 3000000000u);
  EXPECT_FALSE(slideshow::parseReportEventSeq("no event line here\n", seq));
  EXPECT_FALSE(slideshow::parseReportEventSeq("event: \n", seq));
  EXPECT_FALSE(slideshow::parseReportEventSeq("event: abc\n", seq));
  EXPECT_FALSE(slideshow::parseReportEventSeq("event: 99999999999\n", seq));  // overflow
}

// Only a record written under the schema this build understands validates;
// corrupt enum bytes, counts, NULs or an inconsistent candidate count reject
// the WHOLE record.
TEST(SlideshowFailureRecordPure, StrictRecordValidation) {
  slideshow::SlideshowAttempt attempt;
  attempt.eventSeq = 9;
  attempt.reason = slideshow::FailReason::FrameFailed;
  attempt.stage = slideshow::FailStage::Draw;
  attempt.lastShown = "/sleep/last.bmp";
  for (size_t i = 0; i < slideshow::SlideshowAttempt::kMaxFailedCandidates; ++i) {
    attempt.failed[i] = "/sleep/" + std::to_string(i) + ".bmp";
    attempt.failedStage[i] = static_cast<slideshow::FailStage>(i + 1);
  }
  attempt.failedCount = slideshow::SlideshowAttempt::kMaxFailedCandidates;
  slideshow::SlideshowFailureRtc record{};
  slideshow::encodeFailureRtc(attempt, attempt.eventSeq, "1.0.0", record);
  ASSERT_TRUE(slideshow::failureRtcValid(record));

  slideshow::SlideshowAttempt decoded;
  ASSERT_TRUE(slideshow::decodeFailureRtc(record, decoded));
  EXPECT_EQ(decoded.failedCount, 3u);

  auto corrupt = [](const slideshow::SlideshowFailureRtc& base, auto mutation) {
    slideshow::SlideshowFailureRtc broken = base;
    mutation(broken);
    slideshow::SlideshowAttempt out;
    return !slideshow::decodeFailureRtc(broken, out);
  };

  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.schema = slideshow::FAILURE_RTC_SCHEMA + 1; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.schema = slideshow::FAILURE_RTC_SCHEMA - 1; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.reason = 0xFF; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.stage = 0xFF; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.failedCount = 4; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) {
    r.failedStages |= 0x7u << (2 * slideshow::FAILURE_RTC_STAGE_BITS);  // stage 7 in slot 2
  }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) {
    memset(r.lastShown, 'x', sizeof(r.lastShown));  // no NUL anywhere
  }));
  EXPECT_TRUE(
      corrupt(record, [](slideshow::SlideshowFailureRtc& r) { memset(r.failed[0], 'x', sizeof(r.failed[0])); }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) {
    r.failedCount = 0;
    r.failed[0][0] = 'x';  // consistency: no candidates but a candidate tail
  }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.seq = 0; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.seq = UINT32_MAX; }));
  EXPECT_TRUE(corrupt(record, [](slideshow::SlideshowFailureRtc& r) { r.magic = r.magic + 1; }));
}

}  // namespace
