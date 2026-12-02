#pragma once

// Device-side owner of the slideshow failure diagnostics (terminal exits only):
// a per-run RAM accumulator of failed candidates plus the writers — the RTC
// record FIRST (it must survive even on SD trouble) and then exactly ONE
// attempt at the /.crosspoint/slideshow_failure.log report file. The RTC
// record is never cleared on boot or wake; only the next terminal event
// overwrites it (clearPanic()/clearLastLogs() keep their panic-only contract).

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

// Terminal write, once per terminal exit. Records the attempt in RTC first,
// then makes a single SD report attempt (no retry, even on failure or low
// battery) and clears the accumulator. `batteryPercent` < 0 = unavailable.
void commitTerminal(FailReason reason, const std::string& lastShown, uint8_t orderIndex, uint8_t intervalIndex,
                    int8_t batteryPercent, bool usbPowered);

// The terminal stage so far this run (the last failed candidate's stage), or
// Unknown when no candidate failed — used by the callers that derive, not
// guess, the reason.
FailStage lastFailedStage();

// Formatted dump of the RTC record; empty string when no terminal event is
// recorded (cold-boot garbage or a fresh device).
std::string readTerminalReport();

bool hasTerminalRecord();

// Test/simulation hook: drops the RTC record (cold-boot semantics). No
// production call site — real boots keep the record until the next terminal
// event overwrites it.
void clearTerminalRecord();

}  // namespace slideshow::failure
