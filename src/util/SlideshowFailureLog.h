#pragma once

// Device-side owner of the slideshow failure diagnostics (terminal exits only):
// a per-run RAM accumulator of failed candidates plus the writers — the RTC
// record FIRST (it must survive even on SD trouble) and then exactly ONE
// attempt at the /.crosspoint/slideshow_failure.log report file. The RTC
// record carries an event sequence number that the SD report embeds too, so
// CMD:SLIDESHOWLOG can tell the current report from a stale one. The record is
// never cleared on boot or wake; only the next terminal event overwrites it
// (clearPanic()/clearLastLogs() keep their panic-only contract).
//
// COVERAGE: these diagnostics capture terminal exits INSIDE SleepActivity.
// They do NOT guarantee a report for: a lost or corrupt slideshow retained
// state that never reaches continueSlideshow()/renderSlideshowSleepScreen()
// with a usable path, a misclassified wake, a failed SleepActivity
// construction, an SD-init failure before the continuation dispatch, or a
// reset that happens before the terminal handler runs. Extending coverage to
// those cases is a separate agreed change, not part of this mechanism.
//
// Host tests compile this unit with the stubs in test/sleep_slideshow_frames/
// (RTC = ordinary BSS, storage = FILE-backed stub), so keep the HAL surface
// here to Logging + HalStorage.

#include <string>

#include "util/SlideshowFailureRecord.h"

namespace slideshow::failure {

// Clears the per-run candidate accumulator. Called at every slideshow start
// and at every continuation wake, so a new run can never report the previous
// run's failures as its own.
void beginRun();

// One failed candidate (path + determinable stage); bounded, best-effort.
void noteFailedCandidate(const std::string& path, FailStage stage);

// Terminal write, once per terminal exit. Assigns the next event id (the
// previous record's id + 1, or a random era base after cold-boot garbage),
// records the attempt in RTC first, then makes a single SD report attempt
// (no retry, even on failure or low battery) and clears the accumulator.
// `batteryPercent` < 0 = unavailable.
void commitTerminal(FailReason reason, const std::string& lastShown, uint8_t orderIndex, uint8_t intervalIndex,
                    int8_t batteryPercent, bool usbPowered);

// The terminal stage so far this run (the last failed candidate's stage), or
// Unknown when no candidate failed — used by the callers that derive, not
// guess, the reason.
FailStage lastFailedStage();

// Formatted dump of the RTC record only; empty string when no terminal event
// is recorded (cold-boot garbage or a fresh device).
std::string readTerminalReport();

// The full CMD:SLIDESHOWLOG answer: the RTC event (or the no-record line),
// then the SD report state matched by event id.
enum class SdReportMatch : uint8_t {
  Absent,      // no report file on the SD card
  Unreadable,  // the file exists but cannot be read, is empty/oversized, or
               // carries no parseable event id (partial/foreign content)
  Stale,       // readable, but its event id differs from the RTC record
  Current,     // readable event id equals the RTC record's
};

const char* sdReportMatchName(SdReportMatch match);
SdReportMatch classifySdReport(uint32_t expectedSeq);

// RTC part + "SLIDESHOWLOG sd-log=<...>" line; always non-empty. The SD
// report's existence is never treated as PROOF of a successful write — the
// parsed event id decides.
std::string diagnosticReport();

bool hasTerminalRecord();

// Test/simulation hook: drops the RTC record (cold-boot semantics). No
// production call site — real boots keep the record until the next terminal
// event overwrites it.
void clearTerminalRecord();

}  // namespace slideshow::failure
