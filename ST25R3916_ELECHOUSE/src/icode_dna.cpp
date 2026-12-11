#include "icode_dna.h"

#include <algorithm>
#include <cstring>

namespace {
constexpr uint8_t kNxpManufacturer = 0x04;
constexpr uint8_t kReadSignature = 0xBD;
constexpr uint8_t kKnownInfo = IcodeDnaTag::Dsfid | IcodeDnaTag::Afi |
                               IcodeDnaTag::Memory | IcodeDnaTag::IcReference;
// RFAL strips the CRC from the reported length after decoding it into the buffer.
constexpr size_t kCrc = RFAL_NFCV_CRC_LEN;
constexpr uint8_t kFlags = RFAL_NFCV_REQ_FLAG_DEFAULT;
constexpr uint8_t kNdefUnitBytes = 8;
// Keep responses short enough for reliable reception on the I2C reader.
constexpr uint16_t kReadChunkBlocks = 8;
}

bool IcodeDnaTag::hasDnaUid(const Uid &uid) {
  // NXP SL2S6002, table 3. UID type bits 37 and 36 are both set.
  return uid[7] == 0xE0 && uid[6] == kNxpManufacturer &&
         uid[5] == 0x01 && (uid[4] & 0x18) == 0x18;
}

void IcodeDnaTag::formatUid(const Uid &uid, char (&out)[2 * sizeof(Uid) + 1]) {
  constexpr char hex[] = "0123456789ABCDEF";
  for (size_t i = 0; i < sizeof(Uid); ++i) {
    const uint8_t byte = uid[sizeof(Uid) - 1 - i];
    out[2 * i] = hex[byte >> 4];
    out[2 * i + 1] = hex[byte & 0x0F];
  }
  out[2 * sizeof(Uid)] = '\0';
}

ReturnCode IcodeDnaTag::readSystemInfo(const Uid &uid, SystemInfo &info) {
  info = {};
  if (uid[7] != 0xE0) return ERR_PARAM;

  constexpr size_t header = 2 + sizeof(Uid);
  uint8_t response[header + 5 + kCrc] = {};
  uint16_t length = 0;
  const ReturnCode rc = nfc_.rfalNfcvPollerGetSystemInformation(
      kFlags, uid, response, sizeof(response), &length);
  if (rc != ERR_NONE) return rc;
  if (length < header || memcmp(response + 2, uid, sizeof(Uid)) != 0) return ERR_PROTO;

  const uint8_t flags = response[1];
  const size_t expected = header + bool(flags & Dsfid) + bool(flags & Afi) +
                          2 * bool(flags & Memory) + bool(flags & IcReference);
  if ((flags & ~kKnownInfo) || length != expected) return ERR_PROTO;

  size_t offset = header;
  info.flags = flags;
  if (flags & Dsfid) info.dsfid = response[offset++];
  if (flags & Afi) info.afi = response[offset++];
  if (flags & Memory) {
    info.blockCount = uint16_t(response[offset++]) + 1;
    info.blockSize = (response[offset++] & 0x1F) + 1;
  }
  if (flags & IcReference) info.icReference = response[offset];
  return ERR_NONE;
}

ReturnCode IcodeDnaTag::identify(const Uid &uid, SystemInfo &info) {
  info = {};
  if (!hasDnaUid(uid)) return ERR_NOTSUPP;
  const ReturnCode rc = readSystemInfo(uid, info);
  if (rc != ERR_NONE) return rc;
  return (info.flags & Memory) && info.blockCount == UserBlockCount + 1 &&
         info.blockSize == BlockSize ? ERR_NONE : ERR_NOTSUPP;
}

ReturnCode IcodeDnaTag::readSingleBlock(const Uid &uid, uint8_t block, uint8_t *data) {
  uint8_t response[1 + BlockSize + kCrc] = {};
  uint16_t length = 0;
  const ReturnCode rc = nfc_.rfalNfcvPollerReadSingleBlock(
      kFlags, uid, block, response, sizeof(response), &length);
  if (rc != ERR_NONE) return rc;
  if (length != 1 + BlockSize) return ERR_PROTO;
  memcpy(data, response + 1, BlockSize);
  return ERR_NONE;
}

ReturnCode IcodeDnaTag::readUserBlocks(const Uid &uid, uint16_t first, uint16_t count,
                                      uint8_t *data, size_t capacity) {
  if (!data || first >= UserBlockCount || !count || count > UserBlockCount - first) return ERR_PARAM;
  if (!hasDnaUid(uid)) return ERR_NOTSUPP;
  const uint16_t bytes = count * BlockSize;
  if (capacity < bytes) return ERR_NOMEM;
  if (count == 1) return readSingleBlock(uid, first, data);

  uint8_t dataRead[UserBytes];
  uint8_t response[1 + kReadChunkBlocks * BlockSize + kCrc] = {};
  for (uint16_t done = 0; done < count;) {
    const uint16_t batch = std::min<uint16_t>(count - done, kReadChunkBlocks);
    const uint16_t batchBytes = batch * BlockSize;
    uint16_t length = 0;
    const ReturnCode rc = nfc_.rfalNfcvPollerReadMultipleBlocks(
        kFlags, uid, first + done, batch - 1, response, 1 + batchBytes + kCrc, &length);
    if (rc == ERR_NOTSUPP) {
      for (; done < count; ++done) {
        const ReturnCode singleRc = readSingleBlock(uid, first + done, dataRead + done * BlockSize);
        if (singleRc != ERR_NONE) return singleRc;
      }
      break;
    }
    if (rc != ERR_NONE) return rc;
    if (length != 1 + batchBytes) return ERR_PROTO;
    memcpy(dataRead + done * BlockSize, response + 1, batchBytes);
    done += batch;
  }
  memcpy(data, dataRead, bytes);
  return ERR_NONE;
}

ReturnCode IcodeDnaTag::writeUserBlock(const Uid &uid, uint16_t block, const Block &data) {
  if (block >= UserBlockCount) return ERR_PARAM;
  SystemInfo info;
  const ReturnCode rc = identify(uid, info);
  if (rc != ERR_NONE) return rc;
  return nfc_.rfalNfcvPollerWriteSingleBlock(kFlags, uid, block, data, BlockSize);
}

ReturnCode IcodeDnaTag::readCounter(const Uid &uid, Counter &counter) {
  counter = {};
  if (!hasDnaUid(uid)) return ERR_NOTSUPP;
  Block data;
  const ReturnCode rc = readSingleBlock(uid, CounterBlock, data);
  if (rc != ERR_NONE) return rc;
  counter.value = uint16_t(data[0]) | (uint16_t(data[1]) << 8);
  counter.protection = data[3];
  return ERR_NONE;
}

ReturnCode IcodeDnaTag::readOriginalitySignature(const Uid &uid, Signature &signature) {
  if (!hasDnaUid(uid)) return ERR_NOTSUPP;
  uint8_t response[1 + SignatureLength + kCrc] = {};
  uint16_t length = 0;
  const ReturnCode rc = nfc_.rfalNfcvPollerTransceiveReq(
      kReadSignature, kFlags, kNxpManufacturer, uid, nullptr, 0,
      response, sizeof(response), &length);
  if (rc != ERR_NONE) return rc;
  if (length != 1 + SignatureLength) return ERR_PROTO;
  memcpy(signature, response + 1, SignatureLength);
  return ERR_NONE;
}

ReturnCode IcodeDnaTag::detectNdef(const Uid &uid, ndefInfo &info, size_t &maxMessageLength) {
  info = {};
  maxMessageLength = 0;
  SystemInfo tagInfo;
  ReturnCode rc = identify(uid, tagInfo);
  if (rc != ERR_NONE) return rc;

  // Reject a CC that would give NDEF access to the counter, before NdefClass
  // scans TLVs or prepares any write. The CC's area size excludes the CC itself.
  uint8_t cc[2 * BlockSize] = {};
  rc = readUserBlocks(uid, 0, 2, cc, sizeof(cc));
  if (rc != ERR_NONE) return rc;
  if (cc[0] != 0xE1 && cc[0] != 0xE2) return ERR_NOTFOUND;
  const uint8_t ccSize = cc[2] != 0 ? 4 : 8;
  const uint16_t units = cc[2] != 0 ? cc[2] : (uint16_t(cc[6]) << 8) | cc[7];
  if (units == 0 || units > (UserBytes - ccSize) / kNdefUnitBytes) return ERR_PROTO;

  rfalNfcDevice device = {};
  device.type = RFAL_NFC_LISTEN_TYPE_NFCV;
  device.rfInterface = RFAL_NFC_INTERFACE_RF;
  memcpy(device.dev.nfcv.InvRes.UID, uid, sizeof(Uid));
  device.nfcidLen = sizeof(Uid);
  rc = ndef_.ndefPollerContextInitialization(&device);
  if (rc == ERR_NONE) rc = ndef_.ndefPollerNdefDetect(&info);
  if (rc != ERR_NONE) return rc;

  if (info.areaLen != units * kNdefUnitBytes ||
      info.areaAvalableSpaceLen > info.areaLen || info.messageLen > info.areaAvalableSpaceLen) {
    return ERR_PROTO;
  }
  // The current RFAL writer always appends a one-byte Terminator TLV.
  if (info.areaAvalableSpaceLen > 0) maxMessageLength = info.areaAvalableSpaceLen - 1;
  return ERR_NONE;
}

ReturnCode IcodeDnaTag::readNdef(const Uid &uid, uint8_t *data,
                                uint16_t capacity, uint32_t &length) {
  length = 0;
  if (!data) return ERR_PARAM;
  ndefInfo info;
  size_t maxMessageLength;
  const ReturnCode rc = detectNdef(uid, info, maxMessageLength);
  if (rc != ERR_NONE || info.messageLen == 0) return rc;
  if (info.messageLen > capacity) return ERR_NOMEM;
  return ndef_.ndefPollerReadRawMessage(data, capacity, &length);
}

ReturnCode IcodeDnaTag::writeNdef(const Uid &uid, const uint8_t *data, uint16_t length) {
  if (!data) return ERR_PARAM;
  ndefInfo info;
  size_t maxMessageLength;
  const ReturnCode rc = detectNdef(uid, info, maxMessageLength);
  if (rc != ERR_NONE) return rc;
  if (info.state != NDEF_STATE_READWRITE && info.state != NDEF_STATE_INITIALIZED) return ERR_REQUEST;
  if (info.areaAvalableSpaceLen == 0 || length > maxMessageLength) return ERR_NOMEM;
  return ndef_.ndefPollerWriteRawMessage(data, length);
}
