#include "util/SlideshowFailureRecord.h"

#include <cstdio>

namespace slideshow {

void formatFailureReport(const SlideshowAttempt& attempt, const char* fwVersion, const bool truncatedPaths,
                         std::string& out) {
  char line[96];
  out.clear();
  out.reserve(768);
  out += "CrossPoint slideshow failure report\n";
  snprintf(line, sizeof(line), "event: %lu\n", static_cast<unsigned long>(attempt.eventSeq));
  out += line;
  snprintf(line, sizeof(line), "version: %s\n", fwVersion);
  out += line;
  snprintf(line, sizeof(line), "reason: %s\n", failReasonName(attempt.reason));
  out += line;
  snprintf(line, sizeof(line), "stage: %s\n", failStageName(attempt.stage));
  out += line;
  if (attempt.lastShown.empty()) {
    out += "last shown: none\n";
  } else {
    out += "last shown: ";
    out += attempt.lastShown;
    if (truncatedPaths) out += " (tail)";
    out += '\n';
  }
  out += "failed frames:\n";
  if (attempt.failedCount == 0) {
    out += "  none\n";
  } else {
    for (size_t i = 0; i < attempt.failedCount && i < SlideshowAttempt::kMaxFailedCandidates; ++i) {
      snprintf(line, sizeof(line), "  %u: ", static_cast<unsigned>(i + 1));
      out += line;
      out += attempt.failed[i].empty() ? "?" : attempt.failed[i];
      snprintf(line, sizeof(line), " (%s) (tail)\n", failStageName(attempt.failedStage[i]));
      out += line;
    }
  }
  snprintf(line, sizeof(line), "order: %s\n", failOrderName(attempt.orderIndex));
  out += line;
  snprintf(line, sizeof(line), "interval: %u min\n", static_cast<unsigned>(intervalMinutes(attempt.intervalIndex)));
  out += line;
  if (attempt.batteryPercent < 0) {
    out += "battery: unknown\n";
  } else {
    snprintf(line, sizeof(line), "battery: %d%%\n", static_cast<int>(attempt.batteryPercent));
    out += line;
  }
  snprintf(line, sizeof(line), "usb: %s\n", attempt.usbPowered ? "yes" : "no");
  out += line;
}

}  // namespace slideshow
