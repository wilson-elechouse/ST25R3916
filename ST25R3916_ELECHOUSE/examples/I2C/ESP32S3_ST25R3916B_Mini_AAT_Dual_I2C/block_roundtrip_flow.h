#pragma once
#include <stdint.h>
#include <string.h>

struct BlockRoundTripResult {
  enum Status { PrecheckFailed, JournalFailed, Passed, FailedRestored, RestoreRequired, JournalClearFailed };
  Status status = PrecheckFailed;
  bool writeOk = false, verifyOk = false, restoreOk = false;
};

// Io owns a specific antenna, UID and block. Once any write is attempted,
// restore is mandatory even when the write ACK is lost or test read fails.
template<class Io>
bool restoreBlock(Io &io, const uint8_t *original, uint8_t length) {
  uint8_t readback[32] = {};
  if (!original || !length || length > sizeof(readback)) return false;
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    io.stage("RESTORE_WRITE");
    (void)io.write(original);
    io.stage("RESTORE_READ");
    if (io.read(readback) && !memcmp(readback, original, length)) return true;
  }
  return false;
}

template<class Io>
BlockRoundTripResult testBlockRoundTrip(Io &io, const uint8_t *original,
                                       const uint8_t *pattern, uint8_t length) {
  BlockRoundTripResult result;
  uint8_t readback[32] = {};
  if (!original || !pattern || !length || length > sizeof(readback) || !memcmp(original, pattern, length)) return result;
  io.stage("PRECHECK");
  if (!io.read(readback) || memcmp(readback, original, length)) return result;
  if (!io.saveJournal()) { result.status = BlockRoundTripResult::JournalFailed; return result; }
  io.stage("TEST_WRITE");
  result.writeOk = io.write(pattern);
  io.stage("TEST_READ");
  result.verifyOk = io.read(readback) && !memcmp(readback, pattern, length);
  result.restoreOk = restoreBlock(io, original, length);
  if (!result.restoreOk) { result.status = BlockRoundTripResult::RestoreRequired; return result; }
  if (!io.clearJournal()) { result.status = BlockRoundTripResult::JournalClearFailed; return result; }
  result.status = result.writeOk && result.verifyOk ? BlockRoundTripResult::Passed : BlockRoundTripResult::FailedRestored;
  return result;
}
