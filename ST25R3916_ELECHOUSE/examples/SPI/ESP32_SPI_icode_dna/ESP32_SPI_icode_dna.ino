#include <Arduino.h>
#include <SPI.h>
#include <icode_dna.h>
#include <rfal_product.h>

#if defined(CONFIG_IDF_TARGET_ESP32S3)
constexpr int kSck = 12, kMiso = 13, kMosi = 11, kSs = 10, kIrq = 4;
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
constexpr int kSck = 2, kMiso = 10, kMosi = 3, kSs = 7, kIrq = 6;
#else
constexpr int kSck = 18, kMiso = 19, kMosi = 23, kSs = 5, kIrq = 4;
#endif

RfalRfST25R3916Class radio(&SPI, kSs, kIrq);
RfalNfcClass nfc(&radio);
RfalProductReader reader(radio, nfc);
IcodeDnaTag dna(nfc);
const RfalAntennaProfile antenna;
bool ready = false;

void setup() {
  Serial.begin(115200);
  pinMode(kSs, OUTPUT);
  digitalWrite(kSs, HIGH);
  SPI.begin(kSck, kMiso, kMosi, kSs);
  const auto rc = nfc.rfalNfcInitialize();
  Serial.printf("ICODE_DNA_SPI rc=%u\n", rc);
  ready = rc == ERR_NONE;
}

void inspect(const IcodeDnaTag::Uid &uid) {
  char label[17];
  IcodeDnaTag::formatUid(uid, label);
  IcodeDnaTag::SystemInfo info;
  const auto rc = dna.identify(uid, info);
  Serial.printf("NFCV uid=%s dna_rc=%u blocks=%u size=%u ic_ref=%02X\n",
                label, rc, info.blockCount, info.blockSize, info.icReference);
  if (rc != ERR_NONE) return;

  IcodeDnaTag::Block data;
  Serial.printf("READ block=0 rc=%u\n", dna.readUserBlocks(uid, 0, 1, data, sizeof(data)));
  IcodeDnaTag::Counter counter;
  const auto counterRc = dna.readCounter(uid, counter);
  Serial.printf("COUNTER rc=%u value=%u protection=%02X\n", counterRc, counter.value, counter.protection);

  IcodeDnaTag::Signature signature;
  const auto sigRc = dna.readOriginalitySignature(uid, signature);
  Serial.printf("SIGNATURE rc=%u", sigRc);
  if (sigRc == ERR_NONE) {
    Serial.print(" value=");
    for (uint8_t byte : signature) Serial.printf("%02X", byte);
  }
  Serial.println();
}

void loop() {
  if (ready) {
    auto rc = reader.start(antenna, true);
    if (rc == ERR_NONE) {
      rfalNfcvListenDevice tags[4] = {};
      uint8_t count = 0;
      rc = nfc.rfalNfcvPollerCollisionResolution(RFAL_COMPLIANCE_MODE_NFC, 4, tags, &count);
      if (rc == ERR_NONE) {
        for (uint8_t i = 0; i < count; ++i) inspect(tags[i].InvRes.UID);
      }
      const auto offRc = reader.fieldOff();
      if (offRc != ERR_NONE) Serial.printf("FIELD_OFF rc=%u\n", offRc);
    }
    if (rc != ERR_NONE) Serial.printf("INVENTORY rc=%u\n", rc);
  }
  delay(1500);
}
