#include "SlideshowFailureLog.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_attr.h>

#include <cstring>

#ifndef CROSSPOINT_VERSION
#define CROSSPOINT_VERSION "unknown"
#endif

namespace slideshow::failure {

namespace {

// Per-run BSS accumulator: at most MAX_FRAME_ATTEMPTS failed candidates, kept
// as bounded tails — the same shape both the SD report lines and the RTC
// record need, and SdFat long names can exceed any fixed buffer.
constexpr size_t kRunPathTail = 64;
char candidatePath[SlideshowAttempt::kMaxFailedCandidates][kRunPathTail];
FailStage candidateStage[SlideshowAttempt::kMaxFailedCandidates] = {};
size_t candidateCount = 0;

}  // namespace

// RTC_NOINIT: survives deep sleep; cold-boot garbage is magic-guarded. Only a
// newer terminal event overwrites it — no boot or wake path clears it, which
// is what keeps it independent of clearPanic()/clearLastLogs().
RTC_NOINIT_ATTR SlideshowFailureRtc terminalRecord;

void beginRun() { candidateCount = 0; }

void noteFailedCandidate(const std::string& path, const FailStage stage) {
  if (candidateCount >= SlideshowAttempt::kMaxFailedCandidates) return;
  copyPathTail(candidatePath[candidateCount], sizeof(candidatePath[candidateCount]), path);
  candidateStage[candidateCount] = stage;
  ++candidateCount;
}

FailStage lastFailedStage() { return candidateCount > 0 ? candidateStage[candidateCount - 1] : FailStage::Unknown; }

void commitTerminal(const FailReason reason, const std::string& lastShown, const uint8_t orderIndex,
                    const uint8_t intervalIndex, const int8_t batteryPercent, const bool usbPowered) {
  SlideshowAttempt attempt;
  attempt.reason = reason;
  attempt.stage = lastFailedStage();
  attempt.lastShown = lastShown;
  for (size_t i = 0; i < candidateCount; ++i) {
    attempt.failed[i].assign(candidatePath[i]);
    attempt.failedStage[i] = candidateStage[i];
  }
  attempt.failedCount = candidateCount;
  attempt.orderIndex = orderIndex;
  attempt.intervalIndex = intervalIndex;
  attempt.batteryPercent = batteryPercent;
  attempt.usbPowered = usbPowered;

  // RTC first: the record must outlive the SD attempt whatever it does. The
  // record holds only the LAST terminal event, so a newer commit replaces any
  // earlier evidence (accepted last-event semantics).
  terminalRecord.magic = 0;  // only fully written records are valid
  encodeFailureRtc(attempt, CROSSPOINT_VERSION, terminalRecord);

  // Exactly one SD write attempt — no retry on failure, and no repeated write
  // cycles on a low battery; the RTC record is the fallback in both cases.
  std::string report;
  formatFailureReport(attempt, CROSSPOINT_VERSION, /*truncatedPaths=*/false, report);
  if (Storage.writeFile(SLIDESHOW_FAILURE_LOG_PATH, report.c_str())) {
    LOG_INF("SLD", "Slideshow failure report written to SD");
  } else {
    LOG_ERR("SLD", "Slideshow failure report SD write failed (RTC record kept)");
  }

  beginRun();
}

bool hasTerminalRecord() { return failureRtcValid(terminalRecord); }

void clearTerminalRecord() { terminalRecord.magic = 0; }

std::string readTerminalReport() {
  SlideshowAttempt attempt;
  if (!decodeFailureRtc(terminalRecord, attempt)) return {};
  std::string report;
  formatFailureReport(attempt, terminalRecord.version, /*truncatedPaths=*/true, report);
  return report;
}

}  // namespace slideshow::failure
