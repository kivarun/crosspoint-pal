#include "SlideshowFailureLog.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_attr.h>
#include <esp_random.h>

#include <cstring>

#ifndef CROSSPOINT_VERSION
#define CROSSPOINT_VERSION "unknown"
#endif

namespace slideshow::failure {

// RTC_NOINIT: survives deep sleep; cold-boot garbage is rejected by the
// strict decode (magic + schema + field validation). Only a newer terminal
// event overwrites it — no boot or wake path clears it, which is what keeps
// it independent of clearPanic()/clearLastLogs().
RTC_NOINIT_ATTR SlideshowFailureRtc terminalRecord;

namespace {

// Per-run BSS accumulator: at most MAX_FRAME_ATTEMPTS failed candidates, kept
// as bounded tails — the same shape both the SD report lines and the RTC
// record need, and SdFat long names can exceed any fixed buffer.
constexpr size_t kRunPathTail = 64;
char candidatePath[SlideshowAttempt::kMaxFailedCandidates][kRunPathTail];
FailStage candidateStage[SlideshowAttempt::kMaxFailedCandidates] = {};
size_t candidateCount = 0;

// Cap for reading the SD report back (the report is < 1 KB); anything larger
// is treated as unreadable rather than decoded.
constexpr size_t kSdReportReadCap = 2048;

// Cold-boot sequencing (RTC garbage means the previous era's id is unknown):
// a fresh random era base in the high third of the uint32 range makes a match
// with a leftover report from another era improbable (~2^-26 per era pair),
// and a match would only mislabel a stale report in the serial answer — never
// corrupt state. Deep sleep and esp_restart keep the RTC record, so within an
// era the id is simply the previous record's id + 1.
constexpr uint32_t kEraSeqBase = 0xC0000000u;

uint32_t nextEventSeq() {
  SlideshowAttempt previous;
  if (decodeFailureRtc(terminalRecord, previous) && previous.eventSeq != 0 && previous.eventSeq != UINT32_MAX) {
    return previous.eventSeq + 1;
  }
  return kEraSeqBase | (esp_random() & 0x3FFFFFFu);
}

}  // namespace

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
  attempt.eventSeq = nextEventSeq();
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
  encodeFailureRtc(attempt, attempt.eventSeq, CROSSPOINT_VERSION, terminalRecord);

  // Exactly one SD write attempt — no retry on failure, and no repeated write
  // cycles on a low battery; the RTC record is the fallback in both cases.
  // (writeFile itself writes a temp file and swaps it in only when complete.)
  std::string report;
  formatFailureReport(attempt, CROSSPOINT_VERSION, /*truncatedPaths=*/false, report);
  if (Storage.writeFile(SLIDESHOW_FAILURE_LOG_PATH, report.c_str())) {
    LOG_INF("SLD", "Slideshow failure report written to SD (event %lu)", static_cast<unsigned long>(attempt.eventSeq));
  } else {
    LOG_ERR("SLD", "Slideshow failure report SD write failed (RTC record kept)");
  }

  beginRun();
}

bool hasTerminalRecord() { return failureRtcValid(terminalRecord); }

void clearTerminalRecord() { memset(&terminalRecord, 0, sizeof(terminalRecord)); }

std::string readTerminalReport() {
  SlideshowAttempt attempt;
  if (!decodeFailureRtc(terminalRecord, attempt)) return {};
  std::string report;
  formatFailureReport(attempt, terminalRecord.version, /*truncatedPaths=*/true, report);
  return report;
}

const char* sdReportMatchName(const SdReportMatch match) {
  switch (match) {
    case SdReportMatch::Current:
      return "current";
    case SdReportMatch::Stale:
      return "stale";
    case SdReportMatch::Unreadable:
      return "unreadable";
    case SdReportMatch::Absent:
      break;
  }
  return "absent";
}

SdReportMatch classifySdReport(const uint32_t expectedSeq) {
  // exists() only separates the trivially-absent case; the parsed event id —
  // never the file's existence — decides between stale and current.
  if (!Storage.exists(SLIDESHOW_FAILURE_LOG_PATH)) return SdReportMatch::Absent;
  std::string content;
  if (!Storage.readFileToString("SLD", SLIDESHOW_FAILURE_LOG_PATH, kSdReportReadCap, content)) {
    // Missing, empty, oversized or unreadable: the report cannot be verified.
    return SdReportMatch::Unreadable;
  }
  uint32_t reportedSeq = 0;
  if (!parseReportEventSeq(content, reportedSeq) || !reportComplete(content)) return SdReportMatch::Unreadable;
  if (expectedSeq == 0) return SdReportMatch::Stale;  // no RTC record to confirm against
  return reportedSeq == expectedSeq ? SdReportMatch::Current : SdReportMatch::Stale;
}

std::string diagnosticReport() {
  SlideshowAttempt attempt;
  const bool haveRecord = decodeFailureRtc(terminalRecord, attempt);
  std::string report;
  if (haveRecord) {
    formatFailureReport(attempt, terminalRecord.version, /*truncatedPaths=*/true, report);
  } else {
    report = "SLIDESHOWLOG no terminal event recorded\n";
  }
  const uint32_t expectedSeq = haveRecord ? attempt.eventSeq : 0;
  char line[48];
  snprintf(line, sizeof(line), "SLIDESHOWLOG sd-log=%s\n", sdReportMatchName(classifySdReport(expectedSeq)));
  report += line;
  return report;
}

}  // namespace slideshow::failure
