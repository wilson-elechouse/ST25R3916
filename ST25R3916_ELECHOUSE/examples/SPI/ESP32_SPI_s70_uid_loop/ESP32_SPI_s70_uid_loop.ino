/*
  Example: ESP32_SPI_s70_uid_loop
  Bus: SPI
  Default wiring: ESP32 SCK=18/MISO=19/MOSI=23/SS=5; ESP32-S3 SCK=12/MISO=13/MOSI=11/SS=10; ESP32-C3 SCK=2/MISO=10/MOSI=3/SS=7; IRQ=4 (ESP32/S3) or GPIO6 (C3); LED=2 (ESP32/S3) or GPIO12 (C3, optional)
  Target card: MIFARE One S70 / MIFARE Classic 4K

  Behavior:
    - No card: keep polling for an ISO14443A card.
    - S70 card present: continuously print UID, ATQA, and SAK.
    - No authentication, no block reads, and no card writes are performed.
*/

#include <Arduino.h>
#include <SPI.h>

#include <rfal_mf1.h>
#include <rfal_nfc.h>
#include <rfal_rfst25r3916.h>
#include <st25r3916_config.h>
#include <st_errno.h>

namespace {

#if defined(CONFIG_IDF_TARGET_ESP32S3) || defined(ARDUINO_ESP32S3_DEV)
// ESP32-S3-N16R8 default SPI wiring. Edit these values to match your board.
constexpr uint8_t kSpiBus = FSPI;
constexpr int kPinSck = 12;
constexpr int kPinMiso = 13;
constexpr int kPinMosi = 11;
constexpr int kPinSs = 10;
constexpr int kPinIrq = 4;
constexpr int kPinLed = 2;
#elif defined(CONFIG_IDF_TARGET_ESP32C3) || defined(ARDUINO_ESP32C3_DEV)
// ESP32-C3 default SPI wiring. Edit these values to match your board.
constexpr uint8_t kSpiBus = FSPI;
constexpr int kPinSck = 2;
constexpr int kPinMiso = 10;
constexpr int kPinMosi = 3;
constexpr int kPinSs = 7;
constexpr int kPinIrq = 6;
constexpr int kPinLed = 12;
#else
// Classic ESP32 default SPI wiring. Edit these values to match your board.
constexpr uint8_t kSpiBus = VSPI;
constexpr int kPinSck = 18;
constexpr int kPinMiso = 19;
constexpr int kPinMosi = 23;
constexpr int kPinSs = 5;
constexpr int kPinIrq = 4;
constexpr int kPinLed = 2;
#endif

constexpr unsigned long kNoCardMessageIntervalMs = 2000UL;

SPIClass gSpi(kSpiBus);
RfalRfST25R3916Class gReader(&gSpi, kPinSs, kPinIrq);
RfalNfcClass gNfc(&gReader);

unsigned long gLastCardPrintMs = 0UL;
unsigned long gLastNoCardMessageMs = 0UL;

void waitForSerial()
{
  const unsigned long start = millis();
  while (!Serial && ((millis() - start) < 2000UL)) {
    delay(10);
  }
}

void printBytesInline(const uint8_t *buf, size_t len)
{
  for (size_t i = 0; i < len; i++) {
    if (buf[i] < 0x10U) {
      Serial.print('0');
    }
    Serial.print(buf[i], HEX);
    if (i + 1U < len) {
      Serial.print(' ');
    }
  }
}

void printS70Card(const rfalNfcDevice *device)
{
  const uint8_t atqa[2] = {
    device->dev.nfca.sensRes.anticollisionInfo,
    device->dev.nfca.sensRes.platformInfo
  };

  Serial.print("S70 UID: ");
  printBytesInline(device->nfcid, device->nfcidLen);
  Serial.print("  ATQA: ");
  printBytesInline(atqa, sizeof(atqa));
  Serial.print("  SAK: ");
  if (device->dev.nfca.selRes.sak < 0x10U) {
    Serial.print('0');
  }
  Serial.println(device->dev.nfca.selRes.sak, HEX);
}

void deactivateAndRestart()
{
  const ReturnCode err = gNfc.rfalNfcDeactivate(true);
  if (err != ERR_NONE) {
    Serial.print("Deactivate failed: ");
    Serial.println((int)err);
  }
}

void onNfcStateChange(rfalNfcState state)
{
  if (state == RFAL_NFC_STATE_START_DISCOVERY) {
    digitalWrite(kPinLed, LOW);
    return;
  }

  if (state != RFAL_NFC_STATE_ACTIVATED) {
    return;
  }

  rfalNfcDevice *device = NULL;
  if ((gNfc.rfalNfcGetActiveDevice(&device) != ERR_NONE) || (device == NULL)) {
    Serial.println("Activated card, but failed to fetch card details.");
    deactivateAndRestart();
    return;
  }

  if (!RfalMf1Class::isNfcaDevice(device)) {
    Serial.println("Non-ISO14443A card detected. Ignored.");
    deactivateAndRestart();
    return;
  }

  if (!RfalMf1Class::isLikelyClassic4K(device)) {
    Serial.print("ISO14443A card is not S70/MIFARE Classic 4K. UID: ");
    printBytesInline(device->nfcid, device->nfcidLen);
    Serial.println();
    deactivateAndRestart();
    return;
  }

  digitalWrite(kPinLed, HIGH);
  gLastCardPrintMs = millis();
  printS70Card(device);
  deactivateAndRestart();
}

void printStartupPins()
{
  Serial.println("ESP32 SPI S70 UID loop");
  Serial.println("Reader chip: ST25R3916 / ST25R3916B");
  Serial.print("SCK=");
  Serial.print(kPinSck);
  Serial.print(" MISO=");
  Serial.print(kPinMiso);
  Serial.print(" MOSI=");
  Serial.print(kPinMosi);
  Serial.print(" SS=");
  Serial.print(kPinSs);
  Serial.print(" IRQ=");
  Serial.print(kPinIrq);
  Serial.print(" LED=");
  Serial.println(kPinLed);
  Serial.println("No card writes are performed.");
  Serial.println("Searching for a MIFARE One S70 / MIFARE Classic 4K card...");
}

} // namespace

void setup()
{
  Serial.begin(115200);
  waitForSerial();

  pinMode(kPinLed, OUTPUT);
  digitalWrite(kPinLed, LOW);
  pinMode(kPinSs, OUTPUT);
  digitalWrite(kPinSs, HIGH);

  printStartupPins();

  gSpi.begin(kPinSck, kPinMiso, kPinMosi, kPinSs);

  ReturnCode err = gNfc.rfalNfcInitialize();
  if (err != ERR_NONE) {
    Serial.print("rfalNfcInitialize failed: ");
    Serial.println((int)err);
    while (true) {
      delay(250);
    }
  }

  rfalNfcDiscoverParam discover = {};
  discover.compMode = RFAL_COMPLIANCE_MODE_NFC;
  discover.devLimit = 1U;
  discover.techs2Find = RFAL_NFC_POLL_TECH_A;
  discover.totalDuration = 500U;
  discover.notifyCb = onNfcStateChange;

  err = gNfc.rfalNfcDiscover(&discover);
  if (err != ERR_NONE) {
    Serial.print("rfalNfcDiscover failed: ");
    Serial.println((int)err);
    while (true) {
      delay(250);
    }
  }
}

void loop()
{
  gNfc.rfalNfcWorker();

  const unsigned long now = millis();
  if (((now - gLastCardPrintMs) > kNoCardMessageIntervalMs) &&
      ((now - gLastNoCardMessageMs) > kNoCardMessageIntervalMs)) {
    gLastNoCardMessageMs = now;
    Serial.println("Searching for S70 card...");
  }
}
