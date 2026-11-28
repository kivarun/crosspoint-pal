#pragma once

#include <HalDisplay.h>

#include <cstdint>
#include <vector>

class Bitmap;

// Host stub of GfxRenderer for the sleep-slideshow frame tests: decoders write
// into a real byte buffer through DirectPixelWriter while the panel transfer
// calls are recorded for the assertions.

class GfxRenderer {
 public:
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };

  static constexpr int kWidth = 96;
  static constexpr int kHeight = 96;

  HalDisplay::GrayscaleCapabilities grayscaleCapabilities(HalDisplay::GrayscaleMode) const { return caps_; }
  void setGraySupported(const bool supported) { caps_.supported_ = supported; }

  int getScreenWidth() const { return kWidth; }
  int getScreenHeight() const { return kHeight; }
  int getDisplayWidth() const { return kWidth; }
  int getDisplayHeight() const { return kHeight; }
  int getDisplayWidthBytes() const { return (kWidth + 7) / 8; }
  uint8_t* getWriteTarget() { return framebuffer.data(); }
  int getWriteOriginY() const { return 0; }
  int getWriteRows() const { return kHeight; }
  RenderMode getRenderMode() const { return mode_; }
  bool grayPlanesAreAbsolute() const { return true; }
  bool imagesDitheredInBw() const { return false; }
  Orientation getOrientation() const { return Portrait; }

  void setRenderMode(const RenderMode mode) {
    mode_ = mode;
    modes_.push_back(mode);
  }
  void clearScreen(uint8_t value = 0xFF) { std::vector<uint8_t>(framebuffer.size(), value).swap(framebuffer); }
  bool drawBitmap(const Bitmap& /*bitmap*/, int /*x*/, int /*y*/, int /*pageWidth*/, int /*pageHeight*/,
                  float /*cropX*/, float /*cropY*/, bool /*preserveBackground*/) {
    const bool ok = drawCommands_ == failOnDrawIndex_ ? false : drawOk_;
    drawCommands_++;
    return ok;
  }
  void copyGrayscaleLsbBuffers() { grayCopies_++; }
  void copyGrayscaleMsbBuffers() { grayCopies_++; }
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode mode, HalDisplay::RefreshMode = HalDisplay::HALF_REFRESH,
                            bool = false) {
    grayBaseModes_.push_back(mode);
    return displayBaseOk_;
  }
  void displayGrayBuffer() { grayBufferTransfers_++; }
  void displayBuffer(HalDisplay::RefreshMode mode) {
    bufferTransfers_++;
    lastRefresh_ = mode;
  }
  void invertScreen() {}
  void displayGrayscaleBase(HalDisplay::RefreshMode) { bufferTransfers_++; }

  // Test controls / observation.
  bool drawOk_ = true;
  int failOnDrawIndex_ = -1;  // zero-based drawBitmap call index forced to fail
  void resetTestState() {
    drawOk_ = true;
    failOnDrawIndex_ = -1;
    displayBaseOk_ = true;
    drawCommands_ = 0;
    grayCopies_ = 0;
    bufferTransfers_ = 0;
    grayBufferTransfers_ = 0;
    modes_.clear();
    grayBaseModes_.clear();
    setGraySupported(false);
  }
  bool displayBaseOk_ = true;
  int drawCommands_ = 0;
  int grayCopies_ = 0;
  int bufferTransfers_ = 0;
  int grayBufferTransfers_ = 0;
  std::vector<RenderMode> modes_;
  std::vector<HalDisplay::GrayscaleMode> grayBaseModes_;
  HalDisplay::RefreshMode lastRefresh_ = HalDisplay::HALF_REFRESH;

 private:
  RenderMode mode_ = BW;
  HalDisplay::GrayscaleCapabilities caps_;
  std::vector<uint8_t> framebuffer{std::vector<uint8_t>(static_cast<size_t>(getDisplayWidthBytes()) * kHeight, 0)};
};

extern GfxRenderer gRenderer;
