/*
  ESP32-S3 SuperMini + ELECHOUSE ST25R3916B Mini
  I2C / differential antenna / S50/S70 + NTAG213/T2T + ISO15693 + ISO14443B

  Every cycle:
    detect a supported card -> write one normal user block -> re-detect the
    same UID -> read the block -> compare.

  UID read lights the discrete red LED. A complete write/read/compare pass
  additionally lights the WS2812 blue. Both LEDs share GPIO48 on the tested
  ESP32-S3 SuperMini board.

  Serial output (115200 baud) reports the protocol, UID/PUPI, selected test
  block/page, generated payload, every RFAL/NDEF result, verification result,
  pass/fail counters, and total cycle time.

  WARNING: this is a destructive test. It overwrites Classic block 4, Type 2
  page 8, ISO15693 block 8 (or a safe fallback block), or the Type 4B NDEF.
  Use only test cards whose existing contents may be replaced.
*/

#include <Arduino.h>
#include <Wire.h>
#include <esp32-hal-rmt.h>
#include <string.h>

#include <ndef_class.h>
#include <rfal_mf1.h>
#include <rfal_nfc.h>
#include <rfal_nfcv.h>
#include <rfal_rfst25r3916.h>
#include <rfal_t2t.h>
#include <st25r3916_com.h>
#include <st_errno.h>

namespace {

constexpr int kPinSda = 8;
constexpr int kPinScl = 9;
constexpr int kPinIrq = 4;
constexpr uint8_t kI2cAddress = 0x50U;
constexpr uint32_t kI2cProbeClockHz = 100000UL;
constexpr uint32_t kI2cClockHz = 400000UL;

constexpr uint8_t kClassicTestBlock = 4U;  // Sector 1 data block; not a trailer.
constexpr uint16_t kNfcvPreferredTestBlock = 8U;
constexpr uint16_t kNfcvReservedTailBlocks = 1U;
constexpr uint16_t kNfcvSysInfoBufferLen = 32U;
constexpr uint8_t kT2tTestPage = 8U;
constexpr uint32_t kNdefMaxMessageLen = 256U;
constexpr uint8_t kDefaultKeyA[RFAL_MF1_KEY_LEN] = {
  0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU
};
constexpr uint32_t kCardAcquireTimeoutMs = 600UL;
constexpr uint32_t kCycleIntervalMs = 500UL;
constexpr uint32_t kWaitingReportMs = 2000UL;
constexpr int kLedPin = 48;
constexpr bool kDiscreteLedActiveHigh = true;
constexpr uint8_t kLedBrightness = 24U;

enum class CardKind : uint8_t {
  None,
  S50,
  S70,
  T2t,
  Nfcv,
  Nfcb
};

struct ActiveCard {
  CardKind kind = CardKind::None;
  rfalNfcDevice *device = nullptr;
  uint8_t uid[RFAL_NFCV_UID_LEN] = {};
  uint8_t uidLen = 0U;
};

struct NfcvSystemInfo {
  bool hasMemSize = false;
  bool usedExtendedCommand = false;
  uint8_t infoFlags = 0U;
  uint8_t uid[RFAL_NFCV_UID_LEN] = {};
  uint16_t blockCount = 0U;
  uint8_t blockSize = 0U;
};

RfalRfST25R3916Class gReader(&Wire, kPinIrq);
RfalNfcClass gNfc(&gReader);
RfalMf1Class gMf1(&gReader);
NdefClass gNdef(&gNfc);
rfalNfcDiscoverParam gDiscover = {};

uint32_t gCycleCounter = 0UL;
uint32_t gPassedCycles = 0UL;
uint32_t gFailedCycles = 0UL;
uint32_t gLastCycleEndedMs = 0UL;
uint32_t gLastWaitingReportMs = 0UL;
bool gLedReady = false;
int gLastLedMask = -1;
// Keep this buffer alive in case an RMT transfer completes asynchronously.
rmt_data_t gLedFrame[26] = {};

void waitForSerial()
{
  const uint32_t started = millis();
  while (!Serial && ((millis() - started) < 2000UL)) {
    delay(10);
  }
}

// GPIO48 drives both physical LEDs on this SuperMini revision: the WS2812 DIN
// and a discrete red LED. A complete RMT frame latches the WS2812 blue state,
// then its final DC level controls the discrete red LED.
bool setStageLeds(bool uidRed, bool verifyBlue, bool force = false)
{
  const int mask = (uidRed ? 1 : 0) | (verifyBlue ? 2 : 0);
  if (!force && mask == gLastLedMask) return true;
  if (!gLedReady) return false;

  // 10 MHz RMT: 320 us LOW reset before and after 24-bit GRB data.
  gLedFrame[0] = {};
  gLedFrame[0].duration0 = 1600U;
  gLedFrame[0].duration1 = 1600U;
  const uint8_t grb[3] = {
    0U,
    0U,
    static_cast<uint8_t>(verifyBlue ? kLedBrightness : 0U)
  };

  size_t position = 1U;
  for (uint8_t value : grb) {
    for (int bit = 7; bit >= 0; --bit) {
      const bool one = (value & (1U << bit)) != 0U;
      gLedFrame[position] = {};
      gLedFrame[position].level0 = 1U;
      gLedFrame[position].duration0 = one ? 8U : 4U;
      gLedFrame[position].duration1 = one ? 4U : 8U;
      ++position;
    }
  }
  gLedFrame[25] = gLedFrame[0];

  const uint8_t idle = (uidRed == kDiscreteLedActiveHigh) ? HIGH : LOW;
  if (!rmtSetEOT(kLedPin, idle) ||
      !rmtWrite(kLedPin, gLedFrame, 26U, 100U)) {
    return false;
  }
  gLastLedMask = mask;
  return true;
}

void printHexByte(uint8_t value)
{
  if (value < 0x10U) Serial.print('0');
  Serial.print(value, HEX);
}

void printBytes(const uint8_t *data, size_t length)
{
  for (size_t i = 0; i < length; ++i) {
    printHexByte(data[i]);
    if ((i + 1U) < length) Serial.print(' ');
  }
}

const char *returnCodeName(ReturnCode code)
{
  switch (code) {
    case ERR_NONE: return "ERR_NONE";
    case ERR_REQUEST: return "ERR_REQUEST";
    case ERR_PARAM: return "ERR_PARAM";
    case ERR_PROTO: return "ERR_PROTO";
    case ERR_TIMEOUT: return "ERR_TIMEOUT";
    case ERR_WRONG_STATE: return "ERR_WRONG_STATE";
    case ERR_NOTSUPP: return "ERR_NOTSUPP";
    case ERR_IO: return "ERR_IO";
    case ERR_INCOMPLETE_BYTE: return "ERR_INCOMPLETE_BYTE";
    case ERR_FRAMING: return "ERR_FRAMING";
    case ERR_PAR: return "ERR_PAR";
    case ERR_CRC: return "ERR_CRC";
    default: return "ERR_OTHER";
  }
}

void printResult(const char *operation, ReturnCode code)
{
  Serial.print(operation);
  Serial.print('=');
  Serial.print(returnCodeName(code));
  Serial.print('(');
  Serial.print(static_cast<unsigned int>(code));
  Serial.print(") ");
}

[[noreturn]] void fatal(const char *message, unsigned int code)
{
  (void)gReader.rfalFieldOff();
  (void)setStageLeds(false, false, true);
  while (true) {
    Serial.print("FATAL: ");
    Serial.print(message);
    Serial.print(" code=");
    Serial.println(code);
    delay(2000);
  }
}

uint8_t waitForI2cAddress(uint32_t timeoutMs)
{
  const uint32_t started = millis();
  uint8_t status = 4U;
  do {
    Wire.beginTransmission(kI2cAddress);
    status = static_cast<uint8_t>(Wire.endTransmission(true));
    if (status == 0U) return status;
    delay(20);
  } while ((millis() - started) < timeoutMs);
  return status;
}

ReturnCode configureDifferentialAntenna()
{
  (void)gReader.rfalFieldOff();
  const uint8_t topologyMask =
    ST25R3916_REG_IO_CONF1_single | ST25R3916_REG_IO_CONF1_rfo2;

  ReturnCode error = gReader.st25r3916ChangeRegisterBits(
    ST25R3916_REG_IO_CONF1, topologyMask, 0U
  );
  if (error != ERR_NONE) return error;

  // d_res=0 is the normal full differential drive setting.
  error = gReader.st25r3916ChangeRegisterBits(
    ST25R3916_REG_TX_DRIVER,
    ST25R3916_REG_TX_DRIVER_d_res_mask,
    0U
  );
  if (error != ERR_NONE) return error;

  uint8_t ioConf1 = 0U;
  uint8_t txDriver = 0U;
  error = gReader.st25r3916ReadRegister(ST25R3916_REG_IO_CONF1, &ioConf1);
  if (error != ERR_NONE) return error;
  error = gReader.st25r3916ReadRegister(ST25R3916_REG_TX_DRIVER, &txDriver);
  if (error != ERR_NONE) return error;

  if ((ioConf1 & topologyMask) != 0U ||
      (txDriver & ST25R3916_REG_TX_DRIVER_d_res_mask) != 0U) {
    return ERR_HW_MISMATCH;
  }

  Serial.print("Differential RF verified: IO_CONF1=0x");
  printHexByte(ioConf1);
  Serial.print(" TX_DRIVER=0x");
  printHexByte(txDriver);
  Serial.println();
  return ERR_NONE;
}

bool isLikelyS50(const rfalNfcDevice *device)
{
  if (!RfalMf1Class::isNfcaDevice(device) || device->nfcidLen != 4U) {
    return false;
  }

  const uint16_t atqa =
    (static_cast<uint16_t>(device->dev.nfca.sensRes.platformInfo) << 8) |
    device->dev.nfca.sensRes.anticollisionInfo;
  return (atqa == 0x0004U) && (device->dev.nfca.selRes.sak == 0x08U);
}

bool isNfcvDevice(const rfalNfcDevice *device)
{
  if (device == nullptr) return false;
  return device->type == RFAL_NFC_POLL_TYPE_NFCV ||
         device->type == RFAL_NFC_LISTEN_TYPE_NFCV;
}

bool isT2tDevice(const rfalNfcDevice *device)
{
  if (!RfalMf1Class::isNfcaDevice(device)) return false;
  return device->dev.nfca.type == RFAL_NFCA_T2T &&
         (device->dev.nfca.selRes.sak &
          static_cast<uint8_t>(~RFAL_NFCA_SEL_RES_CONF_MASK)) == 0U;
}

bool isNfcbDevice(const rfalNfcDevice *device)
{
  if (device == nullptr) return false;
  return device->type == RFAL_NFC_POLL_TYPE_NFCB ||
         device->type == RFAL_NFC_LISTEN_TYPE_NFCB;
}

const char *cardKindName(CardKind kind)
{
  switch (kind) {
    case CardKind::S50: return "S50";
    case CardKind::S70: return "S70";
    case CardKind::T2t: return "NTAG/T2T";
    case CardKind::Nfcv: return "ISO15693";
    case CardKind::Nfcb: return "ISO14443B";
    default: return "UNSUPPORTED";
  }
}

bool describeActiveCard(rfalNfcDevice *device, ActiveCard *card)
{
  if (device == nullptr || card == nullptr) return false;
  *card = ActiveCard();
  card->device = device;

  uint32_t unusedUid32 = 0U;
  if (isLikelyS50(device) && RfalMf1Class::getUid32(device, &unusedUid32)) {
    card->kind = CardKind::S50;
    card->uidLen = 4U;
    memcpy(card->uid, device->nfcid, card->uidLen);
    return true;
  }
  if (RfalMf1Class::isLikelyClassic4K(device) &&
      RfalMf1Class::getUid32(device, &unusedUid32)) {
    card->kind = CardKind::S70;
    card->uidLen = 4U;
    memcpy(card->uid, device->nfcid, card->uidLen);
    return true;
  }
  if (isT2tDevice(device) && device->nfcidLen > 0U &&
      device->nfcidLen <= sizeof(card->uid)) {
    card->kind = CardKind::T2t;
    card->uidLen = device->nfcidLen;
    memcpy(card->uid, device->nfcid, card->uidLen);
    return true;
  }
  if (isNfcvDevice(device)) {
    card->kind = CardKind::Nfcv;
    card->uidLen = RFAL_NFCV_UID_LEN;
    memcpy(card->uid, device->dev.nfcv.InvRes.UID, card->uidLen);
    return true;
  }
  if (isNfcbDevice(device) && device->nfcidLen > 0U &&
      device->nfcidLen <= sizeof(card->uid)) {
    card->kind = CardKind::Nfcb;
    card->uidLen = device->nfcidLen;
    memcpy(card->uid, device->nfcid, card->uidLen);
    return true;
  }
  return false;
}

bool sameCard(const ActiveCard &left, const ActiveCard &right)
{
  return left.kind == right.kind &&
         left.uidLen == right.uidLen &&
         left.uidLen > 0U &&
         memcmp(left.uid, right.uid, left.uidLen) == 0;
}

void stopDiscovery()
{
  if (gNfc.rfalNfcGetState() > RFAL_NFC_STATE_IDLE) {
    (void)gNfc.rfalNfcDeactivate(false);
  }
  (void)gReader.rfalFieldOff();
}

bool acquireSupportedCard(const ActiveCard *expected, ActiveCard *card)
{
  if (card == nullptr) return false;
  *card = ActiveCard();

  stopDiscovery();
  delay(10);
  const ReturnCode discoverError = gNfc.rfalNfcDiscover(&gDiscover);
  if (discoverError != ERR_NONE) {
    printResult("DISCOVER", discoverError);
    Serial.println();
    return false;
  }

  const uint32_t started = millis();
  while ((millis() - started) < kCardAcquireTimeoutMs) {
    gNfc.rfalNfcWorker();
    if (gNfc.rfalNfcGetState() != RFAL_NFC_STATE_ACTIVATED) {
      delay(1);
      continue;
    }

    rfalNfcDevice *active = nullptr;
    const ReturnCode getError = gNfc.rfalNfcGetActiveDevice(&active);
    ActiveCard found;
    if (getError != ERR_NONE || !describeActiveCard(active, &found)) {
      stopDiscovery();
      return false;
    }
    if (expected != nullptr && !sameCard(*expected, found)) {
      Serial.println("Different card type/UID detected during verification.");
      stopDiscovery();
      return false;
    }

    delay(60);
    *card = found;
    return true;
  }

  stopDiscovery();
  return false;
}

ReturnCode authenticate(rfalNfcDevice *device, rfalMf1CryptoState *crypto)
{
  uint32_t cardNonce = 0U;
  return gMf1.authenticate(
    crypto,
    device,
    kClassicTestBlock,
    kDefaultKeyA,
    RFAL_MF1_AUTH_KEY_A,
    &cardNonce
  );
}

void makeClassicPattern(CardKind kind,
                        uint32_t cycle,
                        const uint8_t *uid,
                        uint8_t *pattern)
{
  pattern[0] = 'S';
  pattern[1] = (kind == CardKind::S70) ? '7' : '5';
  pattern[2] = '0';
  pattern[3] = 'T';
  pattern[4] = static_cast<uint8_t>(cycle >> 24);
  pattern[5] = static_cast<uint8_t>(cycle >> 16);
  pattern[6] = static_cast<uint8_t>(cycle >> 8);
  pattern[7] = static_cast<uint8_t>(cycle);
  memcpy(&pattern[8], uid, 4U);
  const uint32_t inverted = ~cycle;
  pattern[12] = static_cast<uint8_t>(inverted >> 24);
  pattern[13] = static_cast<uint8_t>(inverted >> 16);
  pattern[14] = static_cast<uint8_t>(inverted >> 8);
  pattern[15] = static_cast<uint8_t>(inverted);
}

bool parseNfcvSystemInfo(const uint8_t *rxBuf,
                         uint16_t receivedLen,
                         bool extended,
                         NfcvSystemInfo *info)
{
  if (rxBuf == nullptr || info == nullptr || receivedLen < 10U) return false;
  *info = NfcvSystemInfo();
  info->usedExtendedCommand = extended;

  size_t index = 1U;  // Skip response flags.
  info->infoFlags = rxBuf[index++];
  if ((index + RFAL_NFCV_UID_LEN) > receivedLen) return false;
  memcpy(info->uid, &rxBuf[index], RFAL_NFCV_UID_LEN);
  index += RFAL_NFCV_UID_LEN;

  if ((info->infoFlags & RFAL_NFCV_SYSINFO_DFSID) != 0U) {
    if ((index + 1U) > receivedLen) return false;
    ++index;
  }
  if ((info->infoFlags & RFAL_NFCV_SYSINFO_AFI) != 0U) {
    if ((index + 1U) > receivedLen) return false;
    ++index;
  }
  if ((info->infoFlags & RFAL_NFCV_SYSINFO_MEMSIZE) == 0U) return true;

  uint16_t blockCountMinusOne = 0U;
  if (extended) {
    if ((index + 3U) > receivedLen) return false;
    blockCountMinusOne = static_cast<uint16_t>(rxBuf[index++]);
    blockCountMinusOne |= static_cast<uint16_t>(rxBuf[index++]) << 8U;
  } else {
    if ((index + 2U) > receivedLen) return false;
    blockCountMinusOne = static_cast<uint16_t>(rxBuf[index++]);
  }
  info->hasMemSize = true;
  info->blockCount = static_cast<uint16_t>(blockCountMinusOne + 1U);
  info->blockSize = static_cast<uint8_t>(rxBuf[index] + 1U);
  return true;
}

ReturnCode readNfcvSystemInfo(const uint8_t *uid, NfcvSystemInfo *info)
{
  uint8_t rxBuf[kNfcvSysInfoBufferLen] = {};
  uint16_t receivedLen = 0U;
  ReturnCode error = gNfc.rfalNfcvPollerGetSystemInformation(
    static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT),
    uid,
    rxBuf,
    sizeof(rxBuf),
    &receivedLen
  );
  if (error == ERR_NONE && parseNfcvSystemInfo(rxBuf, receivedLen, false, info)) {
    return ERR_NONE;
  }

  receivedLen = 0U;
  error = gNfc.rfalNfcvPollerExtendedGetSystemInformation(
    static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT),
    uid,
    static_cast<uint8_t>(RFAL_NFCV_SYSINFO_REQ_ALL),
    rxBuf,
    sizeof(rxBuf),
    &receivedLen
  );
  if (error == ERR_NONE && parseNfcvSystemInfo(rxBuf, receivedLen, true, info)) {
    return ERR_NONE;
  }
  return (error == ERR_NONE) ? ERR_PROTO : error;
}

uint16_t chooseNfcvTestBlock(const NfcvSystemInfo &info)
{
  if (!info.hasMemSize || info.blockCount <= (kNfcvReservedTailBlocks + 1U)) {
    return UINT16_MAX;
  }
  const uint16_t highest = static_cast<uint16_t>(
    info.blockCount - 1U - kNfcvReservedTailBlocks
  );
  return (kNfcvPreferredTestBlock <= highest) ? kNfcvPreferredTestBlock : highest;
}

ReturnCode readNfcvBlock(const uint8_t *uid,
                         uint16_t blockNumber,
                         uint8_t *blockData,
                         uint8_t blockLength)
{
  if (blockData == nullptr || blockLength == 0U ||
      blockLength > RFAL_NFCV_MAX_BLOCK_LEN) return ERR_PARAM;

  uint8_t rxBuf[1U + RFAL_NFCV_MAX_BLOCK_LEN] = {};
  uint16_t receivedLen = 0U;
  ReturnCode error;
  if (blockNumber <= 0xFFU) {
    error = gNfc.rfalNfcvPollerReadSingleBlock(
      static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT), uid,
      static_cast<uint8_t>(blockNumber), rxBuf, sizeof(rxBuf), &receivedLen
    );
  } else {
    error = gNfc.rfalNfcvPollerExtendedReadSingleBlock(
      static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT), uid,
      blockNumber, rxBuf, sizeof(rxBuf), &receivedLen
    );
  }
  if (error != ERR_NONE) return error;
  if (receivedLen < static_cast<uint16_t>(blockLength + 1U)) return ERR_PROTO;
  memcpy(blockData, &rxBuf[1], blockLength);
  return ERR_NONE;
}

ReturnCode writeNfcvBlock(const uint8_t *uid,
                          uint16_t blockNumber,
                          const uint8_t *blockData,
                          uint8_t blockLength)
{
  if (blockData == nullptr || blockLength == 0U ||
      blockLength > RFAL_NFCV_MAX_BLOCK_LEN) return ERR_PARAM;

  ReturnCode error;
  if (blockNumber <= 0xFFU) {
    error = gNfc.rfalNfcvPollerWriteSingleBlock(
      static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT), uid,
      static_cast<uint8_t>(blockNumber), blockData, blockLength
    );
  } else {
    error = gNfc.rfalNfcvPollerExtendedWriteSingleBlock(
      static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT), uid,
      blockNumber, blockData, blockLength
    );
  }

  if (error != ERR_NONE && error != ERR_NOTSUPP) {
    const uint8_t flags = static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_DEFAULT) |
                          static_cast<uint8_t>(RFAL_NFCV_REQ_FLAG_OPTION);
    if (blockNumber <= 0xFFU) {
      error = gNfc.rfalNfcvPollerWriteSingleBlock(
        flags, uid, static_cast<uint8_t>(blockNumber), blockData, blockLength
      );
    } else {
      error = gNfc.rfalNfcvPollerExtendedWriteSingleBlock(
        flags, uid, blockNumber, blockData, blockLength
      );
    }
  }
  return error;
}

void makeNfcvPattern(uint32_t cycle,
                     const uint8_t *uid,
                     uint8_t length,
                     uint8_t *pattern)
{
  for (uint8_t i = 0U; i < length; ++i) {
    const uint8_t cycleByte = static_cast<uint8_t>(cycle >> ((i % 4U) * 8U));
    pattern[i] = static_cast<uint8_t>(0x56U ^ uid[i % RFAL_NFCV_UID_LEN] ^ cycleByte);
  }
}

ReturnCode readT2tWindow(uint8_t startPage, uint8_t *data)
{
  ReturnCode lastError = ERR_TIMEOUT;
  for (uint8_t attempt = 0U; attempt < 2U; ++attempt) {
    uint16_t receivedLen = 0U;
    lastError = gNfc.rfalT2TPollerRead(
      startPage, data, RFAL_T2T_READ_DATA_LEN, &receivedLen
    );
    if (lastError == ERR_NONE && receivedLen == RFAL_T2T_READ_DATA_LEN) {
      return ERR_NONE;
    }
    if (lastError == ERR_NONE) lastError = ERR_PROTO;
    if ((attempt + 1U) < 2U) delay(40);
  }
  return lastError;
}

ReturnCode writeT2tPage(uint8_t page, const uint8_t *data)
{
  ReturnCode lastError = ERR_TIMEOUT;
  for (uint8_t attempt = 0U; attempt < 2U; ++attempt) {
    lastError = gNfc.rfalT2TPollerWrite(page, data);
    if (lastError == ERR_NONE) return ERR_NONE;
    if ((attempt + 1U) < 2U) delay(40);
  }
  return lastError;
}

rfalNfcDevice makeNdefCompatibleDevice(const rfalNfcDevice *device)
{
  rfalNfcDevice normalized = {};
  if (device == nullptr) return normalized;
  memcpy(&normalized, device, sizeof(normalized));
  if (normalized.type == RFAL_NFC_POLL_TYPE_NFCB) {
    normalized.type = RFAL_NFC_LISTEN_TYPE_NFCB;
  }
  return normalized;
}

const char *ndefStateName(ndefState state)
{
  switch (state) {
    case NDEF_STATE_INVALID: return "INVALID";
    case NDEF_STATE_INITIALIZED: return "INITIALIZED";
    case NDEF_STATE_READWRITE: return "READWRITE";
    case NDEF_STATE_READONLY: return "READONLY";
    default: return "UNKNOWN";
  }
}

bool prepareWritableNdef(rfalNfcDevice *device, ndefInfo *info)
{
  ReturnCode error = gNdef.ndefPollerContextInitialization(device);
  printResult("NDEF-CTX", error);
  if (error != ERR_NONE) return false;

  error = gNdef.ndefPollerNdefDetect(info);
  printResult("NDEF-DETECT", error);
  if (error != ERR_NONE) return false;

  Serial.print("NDEF-STATE=");
  Serial.print(ndefStateName(info->state));
  Serial.print(" LEN=");
  Serial.print(info->messageLen);
  Serial.print(" FREE=");
  Serial.print(info->areaAvalableSpaceLen);
  Serial.print(' ');
  return info->state == NDEF_STATE_INITIALIZED ||
         info->state == NDEF_STATE_READWRITE;
}

uint8_t hexDigit(uint8_t value)
{
  value &= 0x0FU;
  return static_cast<uint8_t>((value < 10U) ? ('0' + value) : ('A' + value - 10U));
}

void makeNdefTestMessage(uint32_t cycle, uint8_t *message, size_t *length)
{
  const uint8_t base[] = {
    0xD1U, 0x01U, 0x0DU, 0x54U, 0x02U, 0x65U, 0x6EU,
    'B', '4', ' ', 'T', 'E', 'S', 'T', ' ', '0', '0'
  };
  memcpy(message, base, sizeof(base));
  message[15] = hexDigit(static_cast<uint8_t>(cycle >> 4U));
  message[16] = hexDigit(static_cast<uint8_t>(cycle));
  *length = sizeof(base);
}

bool showVerifyResult(bool match, ReturnCode writeError)
{
  Serial.print("VERIFY=");
  Serial.print(match ? "MATCH" : "MISMATCH");
  if (writeError != ERR_NONE && match) {
    Serial.print(" (write landed despite status)");
  }
  Serial.println(match ? " PASS" : " FAIL");
  if (match && !setStageLeds(true, true)) {
    fatal("LED RMT failed", static_cast<unsigned int>(ERR_IO));
  }
  return match;
}

bool runClassicCycle(const ActiveCard &initial, uint32_t cycle)
{
  uint8_t written[RFAL_MF1_BLOCK_LEN] = {};
  uint8_t readBack[RFAL_MF1_BLOCK_LEN] = {};
  makeClassicPattern(initial.kind, cycle, initial.uid, written);

  Serial.print("CYCLE ");
  Serial.print(cycle);
  Serial.print(" TYPE=");
  Serial.print(cardKindName(initial.kind));
  Serial.print(" UID=");
  printBytes(initial.uid, initial.uidLen);
  Serial.print(" BLOCK=4 DATA=");
  printBytes(written, sizeof(written));
  Serial.print(' ');

  rfalMf1CryptoState writeCrypto = {};
  ReturnCode authWrite = authenticate(initial.device, &writeCrypto);
  printResult("AUTH-W", authWrite);
  if (authWrite != ERR_NONE) {
    Serial.println("FAIL");
    stopDiscovery();
    return false;
  }

  const ReturnCode writeError = gMf1.writeBlock(
    &writeCrypto, kClassicTestBlock, written
  );
  printResult("WRITE", writeError);

  // Always perform an independent read-back. Some cards accept the write even
  // when the final encrypted ACK is missed and WRITE returns a timeout/proto error.
  ActiveCard reacquired;
  if (!acquireSupportedCard(&initial, &reacquired)) {
    Serial.println("READ-ACQUIRE=FAIL FAIL");
    return false;
  }

  rfalMf1CryptoState readCrypto = {};
  const ReturnCode authRead = authenticate(reacquired.device, &readCrypto);
  printResult("AUTH-R", authRead);
  if (authRead != ERR_NONE) {
    Serial.println("FAIL");
    stopDiscovery();
    return false;
  }

  const ReturnCode readError = gMf1.readBlock(
    &readCrypto, kClassicTestBlock, readBack
  );
  printResult("READ", readError);
  stopDiscovery();
  if (readError != ERR_NONE) {
    Serial.println("FAIL");
    return false;
  }

  return showVerifyResult(
    memcmp(written, readBack, sizeof(readBack)) == 0,
    writeError
  );
}

bool runNfcvCycle(const ActiveCard &initial, uint32_t cycle)
{
  NfcvSystemInfo info;
  const ReturnCode sysInfoError = readNfcvSystemInfo(initial.uid, &info);
  printResult("SYSINFO", sysInfoError);
  if (sysInfoError != ERR_NONE || !info.hasMemSize ||
      info.blockSize == 0U || info.blockSize > RFAL_NFCV_MAX_BLOCK_LEN) {
    Serial.println("FAIL");
    stopDiscovery();
    return false;
  }

  const uint16_t blockNumber = chooseNfcvTestBlock(info);
  if (blockNumber == UINT16_MAX || blockNumber >= info.blockCount) {
    Serial.println("NFCV-GEOMETRY=UNSAFE FAIL");
    stopDiscovery();
    return false;
  }

  uint8_t written[RFAL_NFCV_MAX_BLOCK_LEN] = {};
  uint8_t readBack[RFAL_NFCV_MAX_BLOCK_LEN] = {};
  makeNfcvPattern(cycle, initial.uid, info.blockSize, written);

  Serial.print("CYCLE ");
  Serial.print(cycle);
  Serial.print(" TYPE=ISO15693 UID=");
  printBytes(initial.uid, initial.uidLen);
  Serial.print(" BLOCK=");
  Serial.print(blockNumber);
  Serial.print(" SIZE=");
  Serial.print(info.blockSize);
  Serial.print(" DATA=");
  printBytes(written, info.blockSize);
  Serial.print(' ');

  const ReturnCode writeError = writeNfcvBlock(
    initial.uid, blockNumber, written, info.blockSize
  );
  printResult("WRITE", writeError);
  delay(20);

  ActiveCard reacquired;
  if (!acquireSupportedCard(&initial, &reacquired)) {
    Serial.println("READ-ACQUIRE=FAIL FAIL");
    return false;
  }

  const ReturnCode readError = readNfcvBlock(
    reacquired.uid, blockNumber, readBack, info.blockSize
  );
  printResult("READ", readError);
  stopDiscovery();
  if (readError != ERR_NONE) {
    Serial.println("FAIL");
    return false;
  }
  return showVerifyResult(
    memcmp(written, readBack, info.blockSize) == 0,
    writeError
  );
}

bool runT2tCycle(const ActiveCard &initial, uint32_t cycle)
{
  uint8_t written[RFAL_T2T_WRITE_DATA_LEN] = {
    'N', '2', static_cast<uint8_t>(cycle),
    initial.uid[initial.uidLen - 1U]
  };
  uint8_t readWindow[RFAL_T2T_READ_DATA_LEN] = {};

  Serial.print("CYCLE ");
  Serial.print(cycle);
  Serial.print(" TYPE=NTAG/T2T UID=");
  printBytes(initial.uid, initial.uidLen);
  Serial.print(" PAGE=");
  Serial.print(kT2tTestPage);
  Serial.print(" DATA=");
  printBytes(written, sizeof(written));
  Serial.print(' ');

  const ReturnCode writeError = writeT2tPage(kT2tTestPage, written);
  printResult("WRITE", writeError);

  ActiveCard reacquired;
  if (!acquireSupportedCard(&initial, &reacquired)) {
    Serial.println("READ-ACQUIRE=FAIL FAIL");
    return false;
  }
  const ReturnCode readError = readT2tWindow(kT2tTestPage, readWindow);
  printResult("READ", readError);
  stopDiscovery();
  if (readError != ERR_NONE) {
    Serial.println("FAIL");
    return false;
  }
  return showVerifyResult(
    memcmp(written, readWindow, RFAL_T2T_BLOCK_LEN) == 0,
    writeError
  );
}

bool runNfcbCycle(const ActiveCard &initial, uint32_t cycle)
{
  Serial.print("CYCLE ");
  Serial.print(cycle);
  Serial.print(" TYPE=ISO14443B PUPI=");
  printBytes(initial.uid, initial.uidLen);
  Serial.print(" IFACE=");
  Serial.print(static_cast<unsigned int>(initial.device->rfInterface));
  Serial.print(' ');

  if (initial.device->rfInterface != RFAL_NFC_INTERFACE_ISODEP) {
    Serial.println("NOT-ISODEP FAIL");
    stopDiscovery();
    return false;
  }

  rfalNfcDevice normalized = makeNdefCompatibleDevice(initial.device);
  ndefInfo info = {};
  if (!prepareWritableNdef(&normalized, &info)) {
    Serial.println("NOT-WRITABLE-T4B-NDEF FAIL");
    stopDiscovery();
    return false;
  }

  uint8_t written[32] = {};
  size_t writtenLen = 0U;
  makeNdefTestMessage(cycle, written, &writtenLen);
  if (writtenLen > info.areaAvalableSpaceLen) {
    Serial.println("NDEF-NO-SPACE FAIL");
    stopDiscovery();
    return false;
  }

  Serial.print("NDEF-DATA=");
  printBytes(written, writtenLen);
  Serial.print(' ');
  const ReturnCode writeError = gNdef.ndefPollerWriteRawMessage(
    written, static_cast<uint32_t>(writtenLen)
  );
  printResult("WRITE", writeError);

  info = {};
  if (!prepareWritableNdef(&normalized, &info)) {
    Serial.println("NDEF-REFRESH=FAIL FAIL");
    stopDiscovery();
    return false;
  }

  uint8_t readBack[kNdefMaxMessageLen] = {};
  uint32_t readLen = 0U;
  const ReturnCode readError = gNdef.ndefPollerReadRawMessage(
    readBack, sizeof(readBack), &readLen
  );
  printResult("READ", readError);
  stopDiscovery();
  if (readError != ERR_NONE) {
    Serial.println("FAIL");
    return false;
  }
  const bool match = readLen == writtenLen &&
                     memcmp(written, readBack, writtenLen) == 0;
  return showVerifyResult(match, writeError);
}

bool runWriteReadCycle()
{
  ActiveCard card;
  if (!acquireSupportedCard(nullptr, &card)) {
    const uint32_t now = millis();
    if ((now - gLastWaitingReportMs) >= kWaitingReportMs) {
      gLastWaitingReportMs = now;
      Serial.println("Waiting for S50/S70, NTAG213/T2T, ISO15693, or ISO14443B...");
    }
    return false;
  }

  // A supported UID was read: discrete red ON, RGB blue still OFF.
  if (!setStageLeds(true, false)) {
    fatal("LED RMT failed", static_cast<unsigned int>(ERR_IO));
  }

  const uint32_t cycle = ++gCycleCounter;
  if (card.kind == CardKind::S50 || card.kind == CardKind::S70) {
    return runClassicCycle(card, cycle);
  }
  if (card.kind == CardKind::Nfcv) {
    return runNfcvCycle(card, cycle);
  }
  if (card.kind == CardKind::T2t) {
    return runT2tCycle(card, cycle);
  }
  if (card.kind == CardKind::Nfcb) {
    return runNfcbCycle(card, cycle);
  }
  stopDiscovery();
  return false;
}

}  // namespace

void setup()
{
  Serial.begin(115200);
  waitForSerial();

  gLedReady = rmtInit(kLedPin, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, 10000000UL);
  if (!gLedReady) fatal("GPIO48 LED RMT init failed", 0U);
  if (!setStageLeds(false, false, true)) fatal("GPIO48 LEDs off failed", 0U);

  Serial.println();
  Serial.println("ESP32-S3 + ST25R3916B multi-protocol write/read loop");
  Serial.println("SDA=8 SCL=9 IRQ=4 address=0x50 I2C probe=100kHz run=400kHz");
  Serial.println("LED GPIO48 shared: UID=discrete red; verified write/read=WS2812 blue");
  Serial.println("WARNING: test data overwrites Classic block 4, T2T page 8, NFCV block 8, or Type4B NDEF.");

  // Bring the bus up at 100 kHz first so wiring/mode faults are not confused
  // with marginal 400 kHz signal integrity. Card write/read then runs at 400 kHz.
  if (!Wire.begin(kPinSda, kPinScl, kI2cProbeClockHz)) {
    fatal("Wire.begin failed", 0U);
  }
  Wire.setTimeOut(25U);
  const uint8_t probe = waitForI2cAddress(1500UL);
  if (probe != 0U) fatal("no I2C ACK from 0x50 at 100 kHz", probe);

  Wire.setClock(kI2cClockHz);
  delay(5);
  const uint8_t fastProbe = waitForI2cAddress(500UL);
  if (fastProbe != 0U) fatal("no I2C ACK from 0x50 at 400 kHz", fastProbe);

  const ReturnCode initError = gNfc.rfalNfcInitialize();
  if (initError != ERR_NONE) {
    fatal("rfalNfcInitialize failed", static_cast<unsigned int>(initError));
  }

  const ReturnCode topologyError = configureDifferentialAntenna();
  if (topologyError != ERR_NONE) {
    fatal("differential antenna configuration failed",
          static_cast<unsigned int>(topologyError));
  }

  gDiscover.compMode = RFAL_COMPLIANCE_MODE_NFC;
  gDiscover.devLimit = 1U;
  gDiscover.nfcfBR = RFAL_BR_212;
  gDiscover.ap2pBR = RFAL_BR_424;
  gDiscover.totalDuration = 1000U;
  gDiscover.techs2Find = static_cast<uint16_t>(
    RFAL_NFC_POLL_TECH_A | RFAL_NFC_POLL_TECH_B | RFAL_NFC_POLL_TECH_V
  );
  gDiscover.notifyCb = nullptr;

  Serial.println("Ready. Place exactly one supported card on the antenna.");
}

void loop()
{
  if ((millis() - gLastCycleEndedMs) < kCycleIntervalMs) {
    delay(10);
    return;
  }

  // Each transaction starts with both LEDs off. UID acquisition turns red on;
  // a complete write/read match additionally turns blue on.
  if (!setStageLeds(false, false)) {
    fatal("LED RMT failed", static_cast<unsigned int>(ERR_IO));
  }
  const uint32_t cycleStartedMs = millis();
  const bool passed = runWriteReadCycle();
  const uint32_t elapsedMs = millis() - cycleStartedMs;
  if (passed) ++gPassedCycles;
  else ++gFailedCycles;

  Serial.print("TOTAL pass=");
  Serial.print(gPassedCycles);
  Serial.print(" fail=");
  Serial.print(gFailedCycles);
  Serial.print(" elapsed=");
  Serial.print(elapsedMs);
  Serial.println("ms");
  gLastCycleEndedMs = millis();
}
