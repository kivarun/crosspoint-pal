#include <FsHelpers.h>
#include <HalStorage.h>
#include <esp_random.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "GfxRenderer.h"
#include "util/ImageOnlyRenderer.h"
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

bool HalStorage::openFileForRead(const char* /*module*/, const std::string& path, HalFile& file) {
  return file.open(path);
}

bool HalStorage::openFileForWrite(const char* /*module*/, const std::string& path, HalFile& file) {
  if (!file.open(path, true)) return false;
  return true;
}

bool HalStorage::remove(const char* path) { return std::filesystem::remove(path); }

HalFile HalStorage::open(const char* path, const int /*oflag*/) { return HalFile(path); }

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

}  // namespace
