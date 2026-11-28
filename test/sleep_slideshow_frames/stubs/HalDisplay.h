#pragma once

#include <cstdint>

#include "BoardConfig.h"

// Host stub of the display HAL surface the slideshow seam touches. Defines
// the enums the production headers reference and one global `display`.

class HalDisplay {
 public:
  using Controller = BoardConfig::DisplayController;
  struct GrayscaleCapabilities {
    bool supported() const { return supported_; }
    bool supported_ = false;
  };
  enum GrayscaleMode { Overlay, Absolute, Direct };
  enum RefreshMode { FULL_REFRESH, HALF_REFRESH };

  Controller getController() const { return controller_; }
  bool displayGrayscaleBase(GrayscaleMode, RefreshMode = HALF_REFRESH, bool = false) { return true; }
  void displayBuffer(RefreshMode) {}

  Controller controller_ = Controller::SSD1677;
};

extern HalDisplay display;
