#include <Arduino.h>
#include <Wire.h>
#include <icode_dna.h>
#include <rfal_product.h>

namespace {
#if defined(CONFIG_IDF_TARGET_ESP32S3)
constexpr int kSda = 8, kScl = 9, kIrq = 4;
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
constexpr int kSda = 4, kScl = 5, kIrq = 6;
#else
constexpr int kSda = 21, kScl = 22, kIrq = 4;
#endif

constexpr size_t kUserBytes = IcodeDnaTag::UserBytes;
using Uid = IcodeDnaTag::Uid;
using UserArea = uint8_t[kUserBytes];
RfalRfST25R3916Class radio(&Wire, kIrq);
RfalNfcClass nfc(&radio);
RfalProductReader reader(radio, nfc);
IcodeDnaTag dna(nfc);
const RfalAntennaProfile antenna;
bool ready = false;

void printHex(const uint8_t *data, size_t length) {
  for (size_t i = 0; i < length; ++i) Serial.printf("%02X", data[i]);
  Serial.println();
}

void inspect(const Uid &uid) {
  char label[17];
  IcodeDnaTag::formatUid(uid, label);
  IcodeDnaTag::SystemInfo info;
  const auto rc = dna.identify(uid, info);
  Serial.printf("NFCV uid=%s dna_rc=%u flags=%02X blocks=%u size=%u ic_ref=%02X\n",
                label, rc, info.flags, info.blockCount, info.blockSize, info.icReference);
  if (rc != ERR_NONE) return;

  IcodeDnaTag::Block data;
  for (uint8_t block : {uint8_t(0), uint8_t(62)}) {
    const auto readRc = dna.readUserBlocks(uid, block, 1, data, sizeof(data));
    Serial.printf("READ block=%u rc=%u\n", block, readRc);
  }

  IcodeDnaTag::Counter counter;
  const auto counterRc = dna.readCounter(uid, counter);
  Serial.printf("COUNTER rc=%u value=%u protection=%02X\n", counterRc, counter.value, counter.protection);

  IcodeDnaTag::Signature signature;
  const auto sigRc = dna.readOriginalitySignature(uid, signature);
  Serial.printf("SIGNATURE rc=%u", sigRc);
  if (sigRc == ERR_NONE) {
    Serial.print(" value=");
    printHex(signature, sizeof(signature));
  } else {
    Serial.println();
  }

  ndefInfo ndef;
  size_t maxLength;
  const auto ndefRc = dna.detectNdef(uid, ndef, maxLength);
  Serial.printf("NDEF rc=%u message_bytes=%lu writable_capacity=%u\n",
                ndefRc, (unsigned long)ndef.messageLen, unsigned(maxLength));
}

bool verifyReads(const Uid &uid, UserArea &data) {
  const auto rc = dna.readUserBlocks(uid, 0, IcodeDnaTag::UserBlockCount, data, sizeof(data));
  bool match = rc == ERR_NONE;
  for (uint8_t block = 0; match && block < IcodeDnaTag::UserBlockCount; ++block) {
    IcodeDnaTag::Block single;
    const auto readRc = dna.readUserBlocks(uid, block, 1, single, sizeof(single));
    match = readRc == ERR_NONE && memcmp(single, data + block * sizeof(single), sizeof(single)) == 0;
  }
  const bool bounds =
      dna.readUserBlocks(uid, 62, 2, data, sizeof(data)) == ERR_PARAM &&
      dna.readUserBlocks(uid, 0, 0, data, sizeof(data)) == ERR_PARAM &&
      dna.readUserBlocks(uid, 0, 2, data, 7) == ERR_NOMEM;
  Serial.printf("MULTI rc=%u bytes=%u matches_single=%u bounds_rejected=%u\n",
                rc, unsigned(sizeof(data)), match, bounds);
  return match && bounds;
}

bool testBlock(const Uid &uid, unsigned block, const UserArea &before) {
  IcodeDnaTag::Block data = {};
  IcodeDnaTag::Block readback;
  const Uid noTag = {};
  const bool counterRejected = dna.writeUserBlock(noTag, IcodeDnaTag::CounterBlock, data) == ERR_PARAM;
  for (size_t i = 0; i < sizeof(data); ++i) {
    data[i] = before[block * sizeof(data) + i] ^ 0x5A;
  }
  const auto writeRc = dna.writeUserBlock(uid, block, data);
  const auto readRc = dna.readUserBlocks(uid, block, 1, readback, sizeof(readback));
  const bool match = readRc == ERR_NONE && memcmp(data, readback, sizeof(data)) == 0;
  Serial.printf("WRITE block=%u rc=%u read_rc=%u match=%u counter_block_rejected=%u\n",
                block, writeRc, readRc, match, counterRejected);
  return writeRc == ERR_NONE && match && counterRejected;
}

ReturnCode formatTemporaryNdef(const Uid &uid) {
  // The caller has already saved the complete user area for restoration.
  NdefClass formatter(&nfc);
  rfalNfcDevice device = {};
  device.type = RFAL_NFC_LISTEN_TYPE_NFCV;
  device.rfInterface = RFAL_NFC_INTERFACE_RF;
  memcpy(device.dev.nfcv.InvRes.UID, uid, sizeof(Uid));
  device.nfcidLen = sizeof(Uid);
  const auto rc = formatter.ndefPollerContextInitialization(&device);
  if (rc != ERR_NONE) return rc;

  ndefCapabilityContainer cc = {};
  cc.t5t.magicNumber = 0xE1;
  cc.t5t.majorVersion = 1;
  cc.t5t.ccLen = 4;
  cc.t5t.memoryLen = (IcodeDnaTag::UserBytes - cc.t5t.ccLen) / 8;
  return formatter.ndefPollerTagFormat(&cc, 0);
}

bool testNdef(const Uid &uid, bool allowFormat) {
  ndefInfo info;
  size_t maxLength;
  auto detectRc = dna.detectNdef(uid, info, maxLength);
  Serial.printf("NDEF_BEFORE rc=%u max=%u original_bytes=%lu\n",
                detectRc, unsigned(maxLength), (unsigned long)info.messageLen);
  if (allowFormat && detectRc == ERR_NOTFOUND) {
    const auto fmtRc = formatTemporaryNdef(uid);
    Serial.printf("TEMP_FORMAT rc=%u\n", fmtRc);
    if (fmtRc != ERR_NONE) return false;
    detectRc = dna.detectNdef(uid, info, maxLength);
  }
  if (detectRc != ERR_NONE || maxLength < 7 || maxLength >= kUserBytes) return false;

  // A single short NFC Forum Text record, exactly at the writable boundary.
  uint8_t message[kUserBytes] = {0xD1, 0x01, uint8_t(maxLength - 4), 'T', 2, 'e', 'n'};
  memset(message + 7, 'X', maxLength - 7);
  const auto tooLarge = dna.writeNdef(uid, message, maxLength + 1);
  if (tooLarge != ERR_NOMEM) {
    Serial.printf("NDEF_OVERSIZE rc=%u expected=%u\n", tooLarge, ERR_NOMEM);
    return false;
  }
  const auto writeRc = dna.writeNdef(uid, message, maxLength);
  uint8_t readback[kUserBytes];
  uint32_t readLength = 0;
  const auto readRc = dna.readNdef(uid, readback, sizeof(readback), readLength);
  const bool match = readRc == ERR_NONE && readLength == maxLength &&
                     memcmp(message, readback, readLength) == 0;
  Serial.printf("NDEF_TEST capacity=%u oversize_rc=%u write_rc=%u read_rc=%u match=%u\n",
                unsigned(maxLength), tooLarge, writeRc, readRc, match);
  return writeRc == ERR_NONE && match;
}

bool restore(const Uid &uid, const UserArea &before, UserArea &after) {
  auto rc = dna.readUserBlocks(uid, 0, IcodeDnaTag::UserBlockCount, after, sizeof(after));
  if (rc != ERR_NONE) return false;
  for (uint8_t block = 0; block < IcodeDnaTag::UserBlockCount; ++block) {
    const size_t offset = block * IcodeDnaTag::BlockSize;
    IcodeDnaTag::Block saved;
    memcpy(saved, before + offset, sizeof(saved));
    if (memcmp(saved, after + offset, sizeof(saved)) == 0) continue;

    const auto writeRc = dna.writeUserBlock(uid, block, saved);
    const auto readRc = dna.readUserBlocks(uid, block, 1, after + offset, sizeof(saved));
    if (readRc != ERR_NONE || memcmp(saved, after + offset, sizeof(saved)) != 0) {
      Serial.printf("RESTORE_BLOCK block=%u write_rc=%u read_rc=%u\n", block, writeRc, readRc);
    }
  }
  rc = dna.readUserBlocks(uid, 0, IcodeDnaTag::UserBlockCount, after, sizeof(after));
  return rc == ERR_NONE && memcmp(before, after, sizeof(after)) == 0;
}

void roundtrip(const Uid &uid, char action, unsigned block) {
  IcodeDnaTag::SystemInfo info;
  if (dna.identify(uid, info) != ERR_NONE) {
    Serial.println("NO_ICODE_DNA");
    return;
  }
  UserArea before;
  if (!verifyReads(uid, before)) return;
  Serial.print("USER_BACKUP=");
  printHex(before, sizeof(before));
  Serial.flush();
  if (action == 'm') return;

  IcodeDnaTag::Counter counterBefore;
  if (dna.readCounter(uid, counterBefore) != ERR_NONE) {
    Serial.println("COUNTER_BEFORE_FAILED");
    return;
  }
  const bool passed = action == 'w' ? testBlock(uid, block, before) : testNdef(uid, action == 'f');
  UserArea after;
  const bool restored = restore(uid, before, after);
  IcodeDnaTag::Counter counterAfter;
  const auto counterRc = dna.readCounter(uid, counterAfter);
  const bool counterSame = counterRc == ERR_NONE && counterAfter.value == counterBefore.value &&
                           counterAfter.protection == counterBefore.protection;
  Serial.printf("RESULT test=%c pass=%u restored=%u counter_unchanged=%u counter=%u\n",
                action, passed, restored, counterSame, counterAfter.value);
}

void runCommand(const String &line) {
  const auto rc = reader.start(antenna, true);
  if (rc != ERR_NONE) {
    Serial.printf("FIELD rc=%u\n", rc);
    return;
  }
  rfalNfcvListenDevice tags[4] = {};
  uint8_t count = 0;
  const auto scanRc = nfc.rfalNfcvPollerCollisionResolution(RFAL_COMPLIANCE_MODE_NFC, 4, tags, &count);
  Serial.printf("INVENTORY rc=%u count=%u\n", scanRc, count);
  if (scanRc == ERR_NONE && line == "i") {
    for (uint8_t i = 0; i < count; ++i) inspect(tags[i].InvRes.UID);
  } else if (scanRc == ERR_NONE && count == 1) {
    const Uid &uid = tags[0].InvRes.UID;
    char label[17];
    IcodeDnaTag::formatUid(uid, label);
    if (line == "m") {
      roundtrip(uid, 'm', 0);
    } else {
      const String target = line.substring(2, 18);
      const char action = line[0];
      unsigned block = 0;
      bool valid = line[1] == ' ' && target == label;
      if (action == 'w') {
        const String number = line.substring(19);
        valid = valid && line[18] == ' ' && number.length() > 0 && number.length() <= 2;
        for (size_t i = 0; i < number.length(); ++i) {
          valid = valid && isDigit(number[i]);
          block = 10 * block + unsigned(number[i] - '0');
        }
        valid = valid && block < IcodeDnaTag::UserBlockCount;
      } else {
        valid = valid && line.length() == 18 && (action == 'n' || action == 'f');
      }
      if (valid) roundtrip(uid, action, block);
      else Serial.println("EXPECTED_UID_OR_COMMAND_MISMATCH");
    }
  } else {
    Serial.println("PLACE_ONE_TEST_CARD");
  }
  const auto offRc = reader.fieldOff();
  if (offRc != ERR_NONE) Serial.printf("FIELD_OFF rc=%u\n", offRc);
}
}

void setup() {
  Serial.begin(115200);
  const uint32_t started = millis();
  while (!Serial && millis() - started < 2000) delay(10);
  if (!Wire.begin(kSda, kScl, 100000)) {
    Serial.println("ERROR Wire.begin");
    return;
  }
  Wire.setTimeOut(25);
  const auto rc = nfc.rfalNfcInitialize();
  Serial.printf("ICODE_DNA_I2C rc=%u\n", rc);
  ready = rc == ERR_NONE;
  if (ready) {
    Serial.println("i=identify, m=verify reads, w <UID> <block>=write/restore, n <UID>=NDEF/restore, f <UID>=allow temporary format");
    runCommand("i");
  }
}

void loop() {
  if (ready && Serial.available()) {
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.length() > 0) runCommand(line);
  }
  delay(10);
}
