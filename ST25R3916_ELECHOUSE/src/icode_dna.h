#pragma once

#include <ndef_class.h>
#include <rfal_nfc.h>

// Addressed ICODE DNA operations for an active NFC-V field. The caller owns
// the RFAL reader, the discovery loop, and the lifetime of the field.
class IcodeDnaTag {
public:
  static constexpr uint8_t BlockSize = 4;
  static constexpr uint8_t UserBlockCount = 63;
  static constexpr uint8_t CounterBlock = UserBlockCount;
  static constexpr uint16_t UserBytes = BlockSize * UserBlockCount;
  static constexpr uint8_t SignatureLength = 32;
  using Uid = uint8_t[RFAL_NFCV_UID_LEN];
  using Block = uint8_t[BlockSize];
  using Signature = uint8_t[SignatureLength];

  enum InfoFlag : uint8_t { Dsfid = 1, Afi = 2, Memory = 4, IcReference = 8 };

  struct SystemInfo {
    uint8_t flags = 0;
    uint8_t dsfid = 0;
    uint8_t afi = 0;
    uint16_t blockCount = 0;
    uint8_t blockSize = 0;
    uint8_t icReference = 0;
  };

  struct Counter {
    uint16_t value = 0;
    uint8_t protection = 0;
  };

  explicit IcodeDnaTag(RfalNfcClass &nfc) : nfc_(nfc), ndef_(&nfc) {}
  IcodeDnaTag(const IcodeDnaTag &) = delete;
  IcodeDnaTag &operator=(const IcodeDnaTag &) = delete;

  // UID arrays use RFAL wire order. Display order begins with E0.
  static void formatUid(const Uid &uid, char (&out)[2 * sizeof(Uid) + 1]);
  static bool hasDnaUid(const Uid &uid);
  ReturnCode readSystemInfo(const Uid &uid, SystemInfo &info);
  ReturnCode identify(const Uid &uid, SystemInfo &info);

  // Identify the tag before using the DNA-specific APIs.
  ReturnCode readUserBlocks(const Uid &uid, uint16_t first, uint16_t count,
                            uint8_t *data, size_t capacity);
  ReturnCode writeUserBlock(const Uid &uid, uint16_t block, const Block &data);
  ReturnCode readCounter(const Uid &uid, Counter &counter);
  ReturnCode readOriginalitySignature(const Uid &uid, Signature &signature);

  // Uses the NFC-RFAL Type 5 implementation on an already formatted tag.
  // maxMessageLength reserves space for the terminator and excludes block 63.
  ReturnCode detectNdef(const Uid &uid, ndefInfo &info, size_t &maxMessageLength);
  ReturnCode readNdef(const Uid &uid, uint8_t *data, uint16_t capacity, uint32_t &length);
  ReturnCode writeNdef(const Uid &uid, const uint8_t *data, uint16_t length);

private:
  ReturnCode readSingleBlock(const Uid &uid, uint8_t block, uint8_t *data);

  RfalNfcClass &nfc_;
  NdefClass ndef_;
};
