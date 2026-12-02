#pragma once

// Durable diagnostics for a TERMINAL sleep-slideshow exit (the point where the
// slideshow gives up and the ordinary static sleep screen takes over). The
// full attempt is written once to /.crosspoint/slideshow_failure.log (SD). A
// copy is kept in an RTC_NOINIT record that survives deep sleep and every
// normal wake — deliberately independent of the panic log ring, which
// HalSystem::begin() clears on ordinary boots. Every record carries an event
// sequence number: the SD report embeds the same number, so CMD:SLIDESHOWLOG
// can tell the CURRENT report from a stale/partial one. This header is the
// pure core (host-tested): reason/stage vocabulary, the attempt record, the
// compact RTC record with its encode/decode/validation, and the report
// formatting. The device-side accumulator and writers live in
// SlideshowFailureLog.h.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "util/SlideshowPolicy.h"

namespace slideshow {

// Why the slideshow terminated. Every commit site knows its reason; Unknown is
// only for records whose producing call site could not determine a cause — it
// is never substituted for a guessable one.
enum class FailReason : uint8_t {
  Unknown = 0,
  FrameFailed = 1,    // the bounded candidate run exhausted on failed frames
  NoNextImage = 2,    // no candidate frame follows the retained path
  BatteryCutoff = 3,  // low charge on battery power
  FirstFrameFailed = 4,
  NoSource = 5,  // /.sleep and /sleep offer no candidate image
};

// The concrete failure stage of the last failed frame, when determinable.
enum class FailStage : uint8_t {
  Unknown = 0,
  Open = 1,    // the file could not be opened for read
  Parse = 2,   // the image headers could not be parsed
  Decode = 3,  // the pixel decode failed (PNG/JPEG report this stage for any
               // converter failure — those pipelines do not separate open)
  Draw = 4,    // the framebuffer draw or panel transfer failed
  Arm = 5,     // the retained-state re-arm rejected the path
};

inline const char* failReasonName(const FailReason reason) {
  switch (reason) {
    case FailReason::FrameFailed:
      return "frame failed";
    case FailReason::NoNextImage:
      return "no next image";
    case FailReason::BatteryCutoff:
      return "battery cutoff";
    case FailReason::FirstFrameFailed:
      return "first frame failed";
    case FailReason::NoSource:
      return "no source";
    case FailReason::Unknown:
      break;
  }
  return "unknown";
}

inline const char* failStageName(const FailStage stage) {
  switch (stage) {
    case FailStage::Open:
      return "open";
    case FailStage::Parse:
      return "parse";
    case FailStage::Decode:
      return "decode";
    case FailStage::Draw:
      return "draw";
    case FailStage::Arm:
      return "arm";
    case FailStage::Unknown:
      break;
  }
  return "unknown";
}

inline const char* failOrderName(const uint8_t orderIndex) {
  switch (static_cast<Order>(orderIndexClamped(orderIndex))) {
    case Order::Reverse:
      return "reverse";
    case Order::Random:
      return "random";
    case Order::Forward:
      break;
  }
  return "forward";
}

inline constexpr const char* SLIDESHOW_FAILURE_LOG_PATH = "/.crosspoint/slideshow_failure.log";

// The record of one terminal exit. eventSeq is the matching id shared with
// the SD report; lastShown is the full last successfully shown path (empty:
// nothing was shown); the candidates are the failed frames of the CURRENT
// run, in attempt order, kept as BOUNDED PATH TAILS by the device writer
// (SdFat long names can exceed any fixed buffer).
struct SlideshowAttempt {
  static constexpr size_t kMaxFailedCandidates = MAX_FRAME_ATTEMPTS;

  uint32_t eventSeq = 0;  // RTC/SD matching id; 0 = "no sequence known"
  FailReason reason = FailReason::Unknown;
  FailStage stage = FailStage::Unknown;  // failure stage of the last failed frame
  std::string lastShown;                 // empty: nothing was successfully shown
  std::string failed[kMaxFailedCandidates];
  FailStage failedStage[kMaxFailedCandidates] = {};
  size_t failedCount = 0;
  uint8_t orderIndex = ORDER_DEFAULT_INDEX;
  uint8_t intervalIndex = INTERVAL_DEFAULT_INDEX;
  int8_t batteryPercent = -1;  // -1: unavailable
  bool usbPowered = false;
};

// Keeps the path TAIL (the file name identifies the frame; SdFat long names
// can exceed any fixed buffer). `cap` includes the terminating NUL.
inline void copyPathTail(char* dst, const size_t cap, const std::string& src) {
  if (cap == 0) return;
  const size_t len = src.size();
  const size_t skip = len + 1 > cap ? len + 1 - cap : 0;
  strncpy(dst, src.c_str() + skip, cap - 1);
  dst[cap - 1] = '\0';
}

// Truncates at the END (version identifiers keep their head).
inline void copyTruncated(char* dst, const size_t cap, const std::string& src) {
  if (cap == 0) return;
  strncpy(dst, src.c_str(), cap - 1);
  dst[cap - 1] = '\0';
}

// RTC record of the LAST terminal event (write-once: only a newer terminal
// event overwrites it — a routine battery-cutoff exit consequently replaces
// older evidence). Holds the path tail of the last shown frame plus the TAILS
// of ALL failed candidates, their order, their individual failure stages and
// the context fields needed to judge a failure without the SD card.
// rtc_slow_seg is a hard linker budget shared with the panic diagnostics; the
// size below was measured against it (the linked x4c/default envs keep >1.2 KB
// free of the segment with this record in it).
inline constexpr uint8_t FAILURE_RTC_VERSION_TAIL = 12;
inline constexpr size_t FAILURE_RTC_PATH_TAIL = 48;
inline constexpr size_t FAILURE_RTC_CANDIDATES = SlideshowAttempt::kMaxFailedCandidates;
// Three candidates x 3 stage bits: the ninth bit needs the uint16 slot.
inline constexpr size_t FAILURE_RTC_STAGE_BITS = 3;

struct SlideshowFailureRtc {
  uint32_t magic;  // FAILURE_RTC_MAGIC, written LAST
  uint32_t seq;    // event id, shared with the SD report's "event:" line
  uint8_t schema;  // FAILURE_RTC_SCHEMA
  uint8_t reason;  // FailReason
  uint8_t stage;   // FailStage
  uint8_t orderIndex;
  uint8_t intervalIndex;
  uint8_t batteryPercent;  // 0xFF: unavailable
  uint8_t usbPowered;
  uint8_t failedCount;    // 0..FAILURE_RTC_CANDIDATES
  uint16_t failedStages;  // stage of candidates 0..2, 3 bits each
  uint16_t reserved;
  char version[FAILURE_RTC_VERSION_TAIL];
  char lastShown[FAILURE_RTC_PATH_TAIL];
  char failed[FAILURE_RTC_CANDIDATES][FAILURE_RTC_PATH_TAIL];
};
static_assert(sizeof(SlideshowFailureRtc) == 224, "slideshow failure RTC budget");
static_assert(offsetof(SlideshowFailureRtc, magic) == 0, "failure record layout: magic first");
static_assert(offsetof(SlideshowFailureRtc, seq) == 4, "failure record layout: seq after the magic");
static_assert(offsetof(SlideshowFailureRtc, failedStages) == 16, "failure record layout: stage bits packed");
static_assert(offsetof(SlideshowFailureRtc, lastShown) == 32, "failure record layout: paths last");

inline constexpr uint32_t FAILURE_RTC_MAGIC = 0x534C4647;  // 'SLFG'
inline constexpr uint8_t FAILURE_RTC_SCHEMA = 2;           // bumped for the seq + full candidate tails layout
inline constexpr uint8_t FAILURE_BATTERY_UNKNOWN = 0xFF;

// Whole-record validity gate: the right magic AND the schema this build
// understands. Anything else — unknown version, or garbage that hit the magic
// by chance — is rejected, never interpreted.
inline bool failureRtcValid(const SlideshowFailureRtc& record) {
  return record.magic == FAILURE_RTC_MAGIC && record.schema == FAILURE_RTC_SCHEMA;
}

inline void encodeFailureRtc(const SlideshowAttempt& attempt, const uint32_t eventSeq, const std::string& fwVersion,
                             SlideshowFailureRtc& out) {
  out = SlideshowFailureRtc{};
  out.magic = 0;  // invalid until fully written
  out.seq = eventSeq;
  out.schema = FAILURE_RTC_SCHEMA;
  out.reason = static_cast<uint8_t>(attempt.reason);
  out.stage = static_cast<uint8_t>(attempt.stage);
  const bool batteryKnown = attempt.batteryPercent >= 0;
  out.batteryPercent = batteryKnown ? static_cast<uint8_t>(attempt.batteryPercent) : FAILURE_BATTERY_UNKNOWN;
  out.usbPowered = attempt.usbPowered ? 1 : 0;
  out.orderIndex = attempt.orderIndex;
  out.intervalIndex = attempt.intervalIndex;
  out.failedCount = static_cast<uint8_t>(attempt.failedCount);
  out.failedStages = 0;
  for (size_t i = 0; i < attempt.failedCount && i < FAILURE_RTC_CANDIDATES; ++i) {
    out.failedStages |= static_cast<uint16_t>(attempt.failedStage[i]) << (i * FAILURE_RTC_STAGE_BITS);
    copyPathTail(out.failed[i], sizeof(out.failed[i]), attempt.failed[i]);
  }
  copyTruncated(out.version, sizeof(out.version), fwVersion);
  copyPathTail(out.lastShown, sizeof(out.lastShown), attempt.lastShown);
  out.magic = FAILURE_RTC_MAGIC;  // LAST: the record is valid only now
}

// Strict decode: an out-of-range enum byte, a candidate count beyond the
// layout, or any string field without its terminating NUL rejects the WHOLE
// record (returns false) — corrupted content is never interpreted.
inline bool decodeFailureRtc(const SlideshowFailureRtc& record, SlideshowAttempt& out) {
  if (!failureRtcValid(record)) return false;
  constexpr uint8_t kMaxReason = static_cast<uint8_t>(FailReason::NoSource);
  constexpr uint8_t kMaxStage = static_cast<uint8_t>(FailStage::Arm);
  // Event ids are never 0 or UINT32_MAX (see nextEventSeq): a record with
  // such a seq can only be damage that passed the magic/schema checks.
  if (record.seq == 0 || record.seq == UINT32_MAX || record.reason > kMaxReason || record.stage > kMaxStage ||
      record.failedCount > FAILURE_RTC_CANDIDATES) {
    return false;
  }
  out = SlideshowAttempt{};
  out.eventSeq = record.seq;
  out.reason = static_cast<FailReason>(record.reason);
  out.stage = static_cast<FailStage>(record.stage);
  out.batteryPercent =
      record.batteryPercent == FAILURE_BATTERY_UNKNOWN ? -1 : static_cast<int8_t>(record.batteryPercent);
  out.usbPowered = record.usbPowered == 1;
  out.orderIndex = record.orderIndex;
  out.intervalIndex = record.intervalIndex;
  out.failedCount = record.failedCount;
  for (size_t i = 0; i < out.failedCount; ++i) {
    const uint8_t stage = (record.failedStages >> (i * FAILURE_RTC_STAGE_BITS)) & 0x7u;
    if (stage > kMaxStage) return false;
    out.failedStage[i] = static_cast<FailStage>(stage);
  }
  const auto terminated = [](const char* field, const size_t cap) { return memchr(field, '\0', cap) != nullptr; };
  if (!terminated(record.version, sizeof(record.version)) || !terminated(record.lastShown, sizeof(record.lastShown))) {
    return false;  // unterminated field: RTC garbage that hit the magic/schema by chance
  }
  for (size_t i = 0; i < FAILURE_RTC_CANDIDATES; ++i) {
    if (i < out.failedCount && !terminated(record.failed[i], sizeof(record.failed[i]))) return false;
  }
  if (out.failedCount == 0 && record.failed[0][0] != '\0') {
    return false;  // consistency: no candidates must not carry a candidate tail
  }
  out.lastShown = record.lastShown;
  for (size_t i = 0; i < out.failedCount; ++i) out.failed[i] = record.failed[i];
  return true;
}

// Extracts the "event:" sequence number from a report body (SD file or RTC
// dump). False when the line is missing or not a plain decimal number — the
// report is then considered unverifiable (e.g. truncated or foreign content).
inline bool parseReportEventSeq(const std::string& text, uint32_t& out) {
  size_t pos = 0;
  if (!text.starts_with("event: ")) {
    pos = text.find("\nevent: ");
    if (pos == std::string::npos) return false;
    pos += 1;
  }
  pos += 7;  // strlen("event: ")
  size_t end = pos;
  while (end < text.size() && text[end] >= '0' && text[end] <= '9') ++end;
  if (end == pos) return false;
  out = 0;
  for (size_t i = pos; i < end; ++i) {
    const uint32_t digit = static_cast<uint32_t>(text[i] - '0');
    if (out > (UINT32_MAX - digit) / 10) return false;  // overflow: not a trustable id
    out = out * 10 + digit;
  }
  return true;
}

// The report body always ENDS with the fixed "usb: yes|no" line, so a
// truncated or partially written report can be detected cheaply without a
// transaction scheme: a parseable event id alone does not prove completeness.
inline bool reportComplete(const std::string& text) {
  constexpr const char* kLastYes = "usb: yes\n";
  constexpr const char* kLastNo = "usb: no\n";
  if (text.size() < 16) return false;
  return text.ends_with(kLastYes) || text.ends_with(kLastNo);
}

// Human-readable report body (both the SD file and the serial RTC dump).
// Deterministic field order; one line per field, candidates numbered.
// Path lines are appended uncut (paths never overwrite the field label).
// truncatedPaths marks dumps whose LAST-SHOWN path is an RTC tail (candidate
// paths are tails in both reports).
void formatFailureReport(const SlideshowAttempt& attempt, const char* fwVersion, bool truncatedPaths, std::string& out);

}  // namespace slideshow
