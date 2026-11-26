#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <Wire.h>
#include <esp_random.h>
#include <rfal_product.h>
#include "block_roundtrip_flow.h"

// Manual PREP/RUN keeps a recovery journal. The direct ISO15693 test reuses
// the same addressed block operations without opening a recovery transaction.
class BlockRoundTrip {
 public:
  explicit BlockRoundTrip(RfalProductReader &cards) : cards_(cards) {}
  void begin() {
    if (!prefs_.begin("dual-rw-test", false)) { invalid_ = true; status(); return; }
    if (prefs_.isKey("pending")) {
      if (prefs_.getBytesLength("pending") != sizeof(saved_) ||
          prefs_.getBytes("pending", &saved_, sizeof(saved_)) != sizeof(saved_) || !valid(saved_)) invalid_ = true;
      else { prepared_ = pending_ = true; setProfile(); }
    }
    status();
  }
  bool active() const { return prepared_ || pending_ || invalid_; }
  void status() {
    if (invalid_) { Serial.println("RW_INVALID_JOURNAL"); return; }
    if (!active()) { Serial.println("RW_IDLE"); return; }
    printBackup();
  }
  bool automaticV(char antenna, const char *uid, uint8_t drive) {
    if (active() || !selectTarget(antenna, 'V', uid, drive)) return false;
    Wire.setClock(400000);
    const ReturnCode rc = readVBlockGeometry();
    bool passed = false;
    if (rc == ERR_NONE) {
      uint8_t pattern[32] = {}, readback[32] = {};
      esp_fill_random(pattern, saved_.length);
      stage("TEST_WRITE");
      const bool writeOk = write(pattern);
      stage("TEST_READ");
      const bool readOk = read(readback);
      const bool matched = readOk && !memcmp(pattern, readback, saved_.length);
      passed = writeOk && matched;
      Serial.printf("RW_DIRECT_RESULT token=%08lX ant=%c uid=%s block=%u len=%u write_ok=%u read_ok=%u match=%u status=%s\n",
        saved_.token, antenna, uid, saved_.block, saved_.length, writeOk, readOk, matched, passed ? "PASS" : "FAIL");
    } else {
      Serial.printf("RW_DIRECT_ERROR ant=%c uid=%s reason=V_BLOCK_GEOMETRY rc=%u\n", antenna, uid, rc);
    }
    cards_.fieldOff();
    Wire.setClock(100000);
    return passed;
  }
  void command(const char *line, uint8_t driveA, uint8_t driveB) {
    char verb[12] = {}, antenna = 0, kind = 0, uid[24] = {}, token[12] = {}, extra = 0;
    if (sscanf(line, "%11s", verb) != 1) return;
    if (!strcmp(verb, "STATUS")) { status(); return; }
    if (invalid_) { status(); return; }
    if (!strcmp(verb, "CANCEL")) {
      if (pending_) { Serial.println("RW_ERROR reason=RESTORE_REQUIRED"); return; }
      prepared_ = false; Serial.println("RW_IDLE"); return;
    }
    if (!strcmp(verb, "PREP")) {
      if (active()) { Serial.println("RW_ERROR reason=TRANSACTION_ACTIVE"); status(); return; }
      if (sscanf(line, "%11s %c %c %23s %c", verb, &antenna, &kind, uid, &extra) != 4 ||
          (antenna != 'A' && antenna != 'B') || (kind != 'C' && kind != 'V')) {
        Serial.println("RW_ERROR reason=SYNTAX"); return;
      }
      if (prepare(antenna, kind, uid, antenna == 'A' ? driveA : driveB)) printBackup();
      return;
    }
    uint8_t tokenBytes[4] = {};
    if (sscanf(line, "%11s %11s %c", verb, token, &extra) != 2 || !prepared_ ||
        !parseUid(token, tokenBytes, 4, false) || strtoul(token, nullptr, 16) != saved_.token) {
      Serial.println("RW_ERROR reason=TOKEN_OR_STATE"); return;
    }
    if (!strcmp(verb, "RUN") && !pending_) {
      uint8_t pattern[32]; makePattern(pattern);
      runPrepared(pattern);
      return;
    }
    if (!strcmp(verb, "RESTORE") && pending_) {
      recoverPrepared();
      return;
    }
    Serial.println("RW_ERROR reason=COMMAND_OR_PENDING");
    cards_.fieldOff(); Wire.setClock(100000);
  }
  void stage(const char *name) { stage_ = name; }
  bool read(uint8_t *out) {
    ReturnCode rc;
    if (saved_.kind == 'C') {
      rfalNfcaListenDevice tag = classicTag();
      rc = cards_.readClassic(profile_, tag, saved_.block, key_, out);
    } else {
      uint8_t raw[33] = {}; uint16_t len = 0;
      rc = cards_.readBlockV(profile_, saved_.uid, saved_.block, raw, sizeof(raw), len);
      if (rc == ERR_NONE && (len != saved_.length + 1U || (raw[0] & 1))) rc = ERR_PROTO;
      if (rc == ERR_NONE) memcpy(out, raw + 1, saved_.length);
    }
    Serial.printf("RW_STEP token=%08lX phase=%s rc=%u data=", saved_.token, stage_, rc);
    if (rc == ERR_NONE) printHex(out, saved_.length);
    Serial.println();
    return rc == ERR_NONE;
  }
  bool write(const uint8_t *data) {
    ReturnCode rc;
    if (saved_.kind == 'C') {
      rfalNfcaListenDevice tag = classicTag();
      rc = cards_.writeClassic(profile_, tag, saved_.block, key_, data);
    } else rc = cards_.writeBlockV(profile_, saved_.uid, saved_.block, data, saved_.length);
    Serial.printf("RW_STEP token=%08lX phase=%s rc=%u data=", saved_.token, stage_, rc);
    printHex(data, saved_.length); Serial.println();
    return rc == ERR_NONE;
  }
  bool saveJournal() {
    saved_.checksum = checksum(saved_);
    Saved check = {};
    const size_t wrote = prefs_.putBytes("pending", &saved_, sizeof(saved_));
    const bool ok = wrote == sizeof(saved_) && prefs_.getBytes("pending", &check, sizeof(check)) == sizeof(check) &&
      !memcmp(&saved_, &check, sizeof(check));
    pending_ = prefs_.isKey("pending");
    if (!ok && pending_) invalid_ = true;
    Serial.printf("RW_JOURNAL token=%08lX durable=%u\n", saved_.token, ok);
    return ok;
  }
  bool clearJournal() {
    bool ok = prefs_.remove("pending") && !prefs_.isKey("pending");
    if (ok) pending_ = false;
    return ok;
  }
 private:
  static constexpr uint32_t JOURNAL_MAGIC = 0x52575431;
  struct __attribute__((packed)) Saved {
    uint32_t magic;
    uint32_t token;
    uint8_t antenna, kind, driver, sak;
    uint8_t uid[8]; // RFAL wire order, reversed only for NFC-V display.
    uint8_t block, length;
    uint8_t original[32];
    uint32_t checksum;
  } saved_ = {};
  static uint32_t checksum(const Saved &s) {
    uint32_t h = 2166136261UL;
    const auto *p = reinterpret_cast<const uint8_t *>(&s);
    for (size_t i = 0; i < offsetof(Saved, checksum); ++i) h = (h ^ p[i]) * 16777619UL;
    return h;
  }
  static bool valid(const Saved &s) {
    return s.magic == JOURNAL_MAGIC && s.checksum == checksum(s) && s.antenna < 2 && s.driver <= 15 &&
      ((s.kind == 'C' && s.block == 4 && s.length == 16 && (s.sak == 8 || s.sak == 0x18)) ||
       (s.kind == 'V' && s.block == 8 && s.length > 0 && s.length <= 32));
  }
  void setProfile() {
    profile_ = saved_.antenna == 0 ? RfalAntennaProfile::dualA() : RfalAntennaProfile::dualB();
    profile_.driverResistance = saved_.driver; profile_.disableAat = false; // V3 populated AAT capacitors
  }
  rfalNfcaListenDevice classicTag() const {
    rfalNfcaListenDevice tag = {};
    memcpy(tag.nfcId1, saved_.uid, 4); tag.nfcId1Len = 4; tag.selRes.sak = saved_.sak;
    return tag;
  }
  static int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  }
  static bool parseUid(const char *text, uint8_t *out, uint8_t length, bool reverse) {
    if (strlen(text) != length * 2U) return false;
    for (uint8_t i = 0; i < length; ++i) {
      int hi = hexNibble(text[i*2]), lo = hexNibble(text[i*2+1]);
      if (hi < 0 || lo < 0) return false;
      out[reverse ? length-1-i : i] = (hi << 4) | lo;
    }
    return true;
  }
  static void printHex(const uint8_t *data, uint8_t length, bool reverse = false) {
    for (uint8_t i = 0; i < length; ++i) Serial.printf("%02X", data[reverse ? length-1-i : i]);
  }
  void makePattern(uint8_t *pattern) const {
    if (saved_.kind == 'V') {
      // The random token lets recovery reproduce the ISO15693 test pattern.
      const uint32_t mask = saved_.token ? saved_.token : 1;
      for (uint8_t i = 0; i < saved_.length; ++i) {
        pattern[i] = saved_.original[i] ^ uint8_t(mask >> (8 * (i % 4)));
      }
      if (!memcmp(pattern, saved_.original, saved_.length)) pattern[0] ^= 1;
      return;
    }
    for (uint8_t i = 0; i < saved_.length; ++i) pattern[i] = saved_.original[i] ^ (0xA5U ^ i);
  }
  void runPrepared(const uint8_t *pattern) {
    Wire.setClock(400000); // Classic write's second frame must follow its ACK promptly.
    const auto result = testBlockRoundTrip(*this, saved_.original, pattern, saved_.length);
    Serial.printf("RW_RESULT token=%08lX status=%s write_ok=%u test_match=%u restore_match=%u pending=%u\n",
      saved_.token, resultName(result.status), result.writeOk, result.verifyOk, result.restoreOk, pending_ || invalid_);
    if (!pending_ && !invalid_) prepared_ = false;
    cards_.fieldOff();
    Wire.setClock(100000);
  }
  void recoverPrepared() {
    Wire.setClock(400000);
    const bool restored = restoreBlock(*this, saved_.original, saved_.length);
    const bool cleared = restored && clearJournal();
    Serial.printf("RW_RECOVERY token=%08lX restore_match=%u cleared=%u pending=%u\n", saved_.token, restored, cleared, pending_);
    if (cleared) prepared_ = false;
    cards_.fieldOff();
    Wire.setClock(100000);
  }
  void printBackup() {
    uint8_t pattern[32]; makePattern(pattern);
    Serial.printf("RW_BACKUP token=%08lX ant=%c kind=%c uid=", saved_.token, 'A'+saved_.antenna, saved_.kind);
    printHex(saved_.uid, saved_.kind == 'C' ? 4 : 8, saved_.kind == 'V');
    Serial.printf(" block=%u len=%u drive=%u original=", saved_.block, saved_.length, saved_.driver);
    printHex(saved_.original, saved_.length); Serial.print(" test="); printHex(pattern, saved_.length);
    Serial.printf(" pending=%u i2c_hz=400000\n", pending_);
  }
  bool selectTarget(char antenna, char kind, const char *uid, uint8_t drive) {
    saved_ = {}; saved_.magic = JOURNAL_MAGIC; saved_.token = esp_random();
    saved_.antenna = antenna - 'A'; saved_.kind = kind; saved_.driver = drive;
    saved_.block = kind == 'C' ? 4 : 8;
    if (!parseUid(uid, saved_.uid, kind == 'C' ? 4 : 8, kind == 'V')) {
      Serial.println("RW_ERROR reason=UID"); return false;
    }
    setProfile();
    return true;
  }
  ReturnCode readVBlockGeometry() {
    uint8_t info[64] = {}; uint16_t len = 0;
    const ReturnCode rc = cards_.systemInfoV(profile_, saved_.uid, info, sizeof(info), len);
    if (rc != ERR_NONE) return rc;
    size_t pos = 10;
    if (len < pos || (info[0] & 1) || memcmp(info + 2, saved_.uid, 8) || !(info[1] & 4)) return ERR_PROTO;
    if (info[1] & 1) ++pos;
    if (info[1] & 2) ++pos;
    if (pos + 2 > len || unsigned(info[pos]) <= saved_.block || (info[pos + 1] & 0xE0)) return ERR_NOTSUPP;
    saved_.length = (info[pos + 1] & 0x1F) + 1;
    return ERR_NONE;
  }
  bool prepare(char antenna, char kind, const char *uid, uint8_t drive) {
    if (!selectTarget(antenna, kind, uid, drive)) return false;
    Wire.setClock(400000);
    ReturnCode rc = ERR_NONE;
    if (kind == 'C') {
      rfalNfcaListenDevice tags[8] = {}; uint8_t count = 0; bool found = false;
      for (unsigned attempt = 0; attempt < 3 && !found; ++attempt) {
        rc = cards_.scanA(profile_, tags, 8, count);
        for (uint8_t i = 0; i < count; ++i) {
          if (tags[i].nfcId1Len == 4 && !memcmp(tags[i].nfcId1, saved_.uid, 4) &&
              (tags[i].selRes.sak == 8 || tags[i].selRes.sak == 0x18)) {
            saved_.sak = tags[i].selRes.sak; found = true; break;
          }
        }
      }
      if (!found) rc = ERR_NOTFOUND;
      else { saved_.length = 16; rc = ERR_NONE; }
    } else {
      rc = readVBlockGeometry();
    }
    if (rc == ERR_NONE) {
      stage("BACKUP_READ");
      if (!read(saved_.original)) rc = ERR_IO;
    }
    cards_.fieldOff(); Wire.setClock(100000);
    if (rc != ERR_NONE) { Serial.printf("RW_PREP_ERROR rc=%u\n", rc); return false; }
    saved_.checksum = checksum(saved_); prepared_ = true;
    return true;
  }
  static const char *resultName(BlockRoundTripResult::Status s) {
    switch (s) {
      case BlockRoundTripResult::Passed: return "PASS";
      case BlockRoundTripResult::FailedRestored: return "FAIL_RESTORED";
      case BlockRoundTripResult::RestoreRequired: return "RESTORE_REQUIRED";
      case BlockRoundTripResult::JournalClearFailed: return "JOURNAL_CLEAR_FAILED";
      case BlockRoundTripResult::JournalFailed: return "JOURNAL_FAILED";
      default: return "PRECHECK_FAILED";
    }
  }
  RfalProductReader &cards_;
  RfalAntennaProfile profile_;
  Preferences prefs_;
  bool prepared_ = false, pending_ = false, invalid_ = false;
  const char *stage_ = "READ";
  const uint8_t key_[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
};
