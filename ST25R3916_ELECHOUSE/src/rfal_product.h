#pragma once

#include "rfal_mf1.h"

// Product settings are opt-in. Ordinary examples keep their analog defaults.
enum class RfalAntennaPath : uint8_t { Differential, Rfo1, Rfo2 };
struct RfalAntennaProfile {
  RfalAntennaPath path = RfalAntennaPath::Differential;
  int8_t driverResistance = -1;  // -1: leave the protocol analog table unchanged
  bool disableAat = false;
  uint16_t fieldOffMs = 5;
  static RfalAntennaProfile dualA() { return {RfalAntennaPath::Rfo2, 7, true, 5}; }
  static RfalAntennaProfile dualB() { return {RfalAntennaPath::Rfo1, 7, true, 5}; }
};

class RfalProductReader {
 public:
  RfalProductReader(RfalRfST25R3916Class &radio, RfalNfcClass &nfc)
    : radio_(radio), nfc_(nfc), classic_(&radio) {}
  // Never switch a live RF output. apply/verify are also usable by custom pollers.
  ReturnCode fieldOff();
  ReturnCode apply(const RfalAntennaProfile &profile);
  ReturnCode verify(const RfalAntennaProfile &profile);
  ReturnCode start(const RfalAntennaProfile &profile, bool iso15693);
  // Returned entries remain useful on a later collision-resolution error.
  // Each scan ends with the field OFF; count == capacity may be truncated.
  ReturnCode scanA(const RfalAntennaProfile &, rfalNfcaListenDevice *, uint8_t capacity, uint8_t &count);
  ReturnCode scanV(const RfalAntennaProfile &, rfalNfcvListenDevice *, uint8_t capacity, uint8_t &count);
  // Explicit selected NFC-A session for low-level RFAL use. End with fieldOff().
  // Does not activate the high-level RfalNfc discovery/data-exchange context.
  // uid is in RFAL (wire) order, including NFC-V UIDs.
  ReturnCode selectA(const RfalAntennaProfile &, const rfalNfcaListenDevice &, rfalNfcDevice &selected);
  // The following operations select/address the exact UID and end the session.
  ReturnCode readClassic(const RfalAntennaProfile &, const rfalNfcaListenDevice &, uint8_t block,
                         const uint8_t key[6], uint8_t data[16], uint8_t keyType = RFAL_MF1_AUTH_KEY_A);
  ReturnCode writeClassic(const RfalAntennaProfile &, const rfalNfcaListenDevice &, uint8_t block,
                          const uint8_t key[6], const uint8_t data[16], uint8_t keyType = RFAL_MF1_AUTH_KEY_A);
  ReturnCode readType2(const RfalAntennaProfile &, const rfalNfcaListenDevice &, uint8_t page,
                       uint8_t data[16], uint16_t &length);
  // Rejects pages 0..3. Caller must check the exact chip's data area/end pages
  // to avoid dynamic-lock/configuration pages and check the CC write policy.
  ReturnCode writeType2(const RfalAntennaProfile &, const rfalNfcaListenDevice &, uint8_t page,
                        const uint8_t data[4]);
  // Raw ISO15693 response including response flags. Extended addressing is
  // selected for block >255; callers must inspect the tag's memory geometry.
  ReturnCode systemInfoV(const RfalAntennaProfile &, const uint8_t uid[8], uint8_t *, uint16_t capacity, uint16_t &length);
  ReturnCode readBlockV(const RfalAntennaProfile &, const uint8_t uid[8], uint16_t block, uint8_t *, uint16_t capacity, uint16_t &length);
  ReturnCode writeBlockV(const RfalAntennaProfile &, const uint8_t uid[8], uint16_t block, const uint8_t *, uint8_t length, bool option = false);
 private:
  ReturnCode finish(ReturnCode result);
  ReturnCode authenticate(const RfalAntennaProfile &, const rfalNfcaListenDevice &, uint8_t,
                          const uint8_t *, uint8_t, rfalMf1CryptoState &);
  RfalRfST25R3916Class &radio_;
  RfalNfcClass &nfc_;
  RfalMf1Class classic_;
};
