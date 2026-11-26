#include "rfal_product.h"
#include <Arduino.h>
#include <string.h>

namespace {
constexpr uint8_t pathMask = ST25R3916_REG_IO_CONF1_single | ST25R3916_REG_IO_CONF1_rfo2;
uint8_t pathBits(const RfalAntennaProfile &p) {
  return p.path == RfalAntennaPath::Differential ? 0 :
    ST25R3916_REG_IO_CONF1_single | (p.path == RfalAntennaPath::Rfo2 ? ST25R3916_REG_IO_CONF1_rfo2 : 0);
}
bool valid(const RfalAntennaProfile &p) {
  return p.driverResistance >= -1 && p.driverResistance <= 15 &&
    (p.path == RfalAntennaPath::Differential || p.path == RfalAntennaPath::Rfo1 || p.path == RfalAntennaPath::Rfo2);
}
bool validUid(uint8_t len) { return len == 4 || len == 7 || len == 10; }
}

ReturnCode RfalProductReader::fieldOff() {
  ReturnCode rc = radio_.rfalFieldOff();
  uint8_t op = 0;
  if (rc == ERR_NONE) rc = radio_.st25r3916ReadRegister(ST25R3916_REG_OP_CONTROL, &op);
  if (rc == ERR_NONE && (op & ST25R3916_REG_OP_CONTROL_tx_en)) rc = ERR_HW_MISMATCH;
  return rc;
}
ReturnCode RfalProductReader::finish(ReturnCode rc) {
  const ReturnCode off = fieldOff();
  return off != ERR_NONE ? off : rc;
}
ReturnCode RfalProductReader::apply(const RfalAntennaProfile &p) {
  if (!valid(p)) return ERR_PARAM;
  uint8_t op = 0;
  ReturnCode rc = radio_.st25r3916ReadRegister(ST25R3916_REG_OP_CONTROL, &op);
  if (rc != ERR_NONE) return rc;
  if (op & ST25R3916_REG_OP_CONTROL_tx_en) return ERR_WRONG_STATE;
  rc = radio_.st25r3916ChangeRegisterBits(ST25R3916_REG_IO_CONF1, pathMask, pathBits(p));
  if (rc == ERR_NONE && p.driverResistance >= 0)
    rc = radio_.st25r3916ChangeRegisterBits(ST25R3916_REG_TX_DRIVER, ST25R3916_REG_TX_DRIVER_d_res_mask, p.driverResistance);
  if (rc == ERR_NONE && p.disableAat)
    rc = radio_.st25r3916ClrRegisterBits(ST25R3916_REG_IO_CONF2, ST25R3916_REG_IO_CONF2_aat_en);
  return rc == ERR_NONE ? verify(p) : rc;
}
ReturnCode RfalProductReader::verify(const RfalAntennaProfile &p) {
  if (!valid(p)) return ERR_PARAM;
  uint8_t io = 0, tx = 0, io2 = 0;
  ReturnCode rc = radio_.st25r3916ReadRegister(ST25R3916_REG_IO_CONF1, &io);
  if (rc == ERR_NONE) rc = radio_.st25r3916ReadRegister(ST25R3916_REG_TX_DRIVER, &tx);
  if (rc == ERR_NONE) rc = radio_.st25r3916ReadRegister(ST25R3916_REG_IO_CONF2, &io2);
  if (rc != ERR_NONE) return rc;
  return (io & pathMask) == pathBits(p) &&
    (p.driverResistance < 0 || (tx & ST25R3916_REG_TX_DRIVER_d_res_mask) == p.driverResistance) &&
    (!p.disableAat || !(io2 & ST25R3916_REG_IO_CONF2_aat_en)) ? ERR_NONE : ERR_HW_MISMATCH;
}
ReturnCode RfalProductReader::start(const RfalAntennaProfile &p, bool v) {
  ReturnCode rc = fieldOff();
  if (rc != ERR_NONE) return rc;
  if (!valid(p)) return ERR_PARAM;
  delay(p.fieldOffMs);
  rc = v ? nfc_.rfalNfcvPollerInitialize() : nfc_.rfalNfcaPollerInitialize();
  if (rc == ERR_NONE) rc = apply(p); // Protocol analog tables run first.
  if (rc == ERR_NONE) rc = radio_.rfalFieldOnAndStartGT();
  if (rc == ERR_NONE) rc = verify(p);
  return rc == ERR_NONE ? rc : finish(rc);
}
ReturnCode RfalProductReader::scanA(const RfalAntennaProfile &p, rfalNfcaListenDevice *tags, uint8_t cap, uint8_t &count) {
  count = 0;
  if (!tags || !cap) return ERR_PARAM;
  memset(tags, 0, sizeof(*tags) * cap);
  ReturnCode rc = start(p, false);
  if (rc == ERR_NONE) rc = nfc_.rfalNfcaPollerFullCollisionResolution(RFAL_COMPLIANCE_MODE_NFC, cap, tags, &count);
  uint8_t unique = 0;
  for (uint8_t i = 0; i < count && i < cap; ++i) {
    if (!validUid(tags[i].nfcId1Len)) { if (rc == ERR_NONE) rc = ERR_PROTO; continue; }
    bool duplicate = false;
    for (uint8_t j = 0; j < unique; ++j)
      if (tags[i].nfcId1Len == tags[j].nfcId1Len && !memcmp(tags[i].nfcId1, tags[j].nfcId1, tags[i].nfcId1Len)) duplicate = true;
    if (!duplicate) tags[unique++] = tags[i];
  }
  count = unique;
  return finish(rc);
}
ReturnCode RfalProductReader::scanV(const RfalAntennaProfile &p, rfalNfcvListenDevice *tags, uint8_t cap, uint8_t &count) {
  count = 0;
  if (!tags || !cap) return ERR_PARAM;
  memset(tags, 0, sizeof(*tags) * cap);
  ReturnCode rc = start(p, true);
  if (rc == ERR_NONE) rc = nfc_.rfalNfcvPollerCollisionResolution(RFAL_COMPLIANCE_MODE_ISO, cap, tags, &count);
  uint8_t unique = 0;
  for (uint8_t i = 0; i < count && i < cap; ++i) {
    bool duplicate = false;
    for (uint8_t j = 0; j < unique; ++j)
      if (!memcmp(tags[i].InvRes.UID, tags[j].InvRes.UID, 8)) duplicate = true;
    if (!duplicate) tags[unique++] = tags[i];
  }
  count = unique;
  return finish(rc);
}
ReturnCode RfalProductReader::selectA(const RfalAntennaProfile &p, const rfalNfcaListenDevice &tag, rfalNfcDevice &dev) {
  memset(&dev, 0, sizeof(dev));
  if (!validUid(tag.nfcId1Len)) return ERR_PARAM;
  ReturnCode rc = start(p, false);
  if (rc != ERR_NONE) return rc;
  rfalNfcaSensRes atqa = {};
  rc = nfc_.rfalNfcaPollerCheckPresence(RFAL_14443A_SHORTFRAME_CMD_WUPA, &atqa);
  if (rc != ERR_NONE && rc != ERR_RF_COLLISION) return finish(rc);
  dev.type = RFAL_NFC_LISTEN_TYPE_NFCA;
  dev.rfInterface = RFAL_NFC_INTERFACE_RF;
  dev.dev.nfca = tag;
  dev.nfcid = dev.dev.nfca.nfcId1;
  dev.nfcidLen = tag.nfcId1Len;
  rc = nfc_.rfalNfcaPollerSelect(tag.nfcId1, tag.nfcId1Len, &dev.dev.nfca.selRes);
  return rc == ERR_NONE ? rc : finish(rc);
}
ReturnCode RfalProductReader::authenticate(const RfalAntennaProfile &p, const rfalNfcaListenDevice &tag, uint8_t block,
                                          const uint8_t *key, uint8_t type, rfalMf1CryptoState &crypto) {
  if (!key || (type != RFAL_MF1_AUTH_KEY_A && type != RFAL_MF1_AUTH_KEY_B)) return ERR_PARAM;
  // Current Crypto1 helper supports four-byte UID Classic 1K/4K only.
  if (tag.nfcId1Len != 4 || (tag.selRes.sak != 0x08 && tag.selRes.sak != 0x18)) return ERR_NOTSUPP;
  if (tag.selRes.sak == 0x08 && block >= 64) return ERR_PARAM;
  rfalNfcDevice selected;
  ReturnCode rc = selectA(p, tag, selected);
  if (rc == ERR_NONE && selected.dev.nfca.selRes.sak != tag.selRes.sak) rc = ERR_PROTO;
  if (rc == ERR_NONE) rc = classic_.authenticate(&crypto, &selected, block, key, type);
  return rc;
}
ReturnCode RfalProductReader::readClassic(const RfalAntennaProfile &p, const rfalNfcaListenDevice &tag, uint8_t block,
                                         const uint8_t key[6], uint8_t data[16], uint8_t type) {
  if (!data) return ERR_PARAM;
  rfalMf1CryptoState crypto = {};
  ReturnCode rc = authenticate(p, tag, block, key, type, crypto);
  if (rc == ERR_NONE) rc = classic_.readBlock(&crypto, block, data);
  memset(&crypto, 0, sizeof(crypto));
  return finish(rc);
}
ReturnCode RfalProductReader::writeClassic(const RfalAntennaProfile &p, const rfalNfcaListenDevice &tag, uint8_t block,
                                          const uint8_t key[6], const uint8_t data[16], uint8_t type) {
  if (!data || block == 0 || RfalMf1Class::isTrailerBlock(block)) return ERR_PARAM;
  rfalMf1CryptoState crypto = {};
  ReturnCode rc = authenticate(p, tag, block, key, type, crypto);
  if (rc == ERR_NONE) rc = classic_.writeBlock(&crypto, block, data);
  memset(&crypto, 0, sizeof(crypto));
  return finish(rc);
}
ReturnCode RfalProductReader::readType2(const RfalAntennaProfile &p, const rfalNfcaListenDevice &tag, uint8_t page, uint8_t data[16], uint16_t &len) {
  len = 0;
  if (!data) return ERR_PARAM;
  if (tag.selRes.sak != 0) return ERR_NOTSUPP;
  rfalNfcDevice selected;
  ReturnCode rc = selectA(p, tag, selected);
  if (rc == ERR_NONE) rc = nfc_.rfalT2TPollerRead(page, data, 16, &len);
  return finish(rc);
}
ReturnCode RfalProductReader::writeType2(const RfalAntennaProfile &p, const rfalNfcaListenDevice &tag, uint8_t page, const uint8_t data[4]) {
  if (!data || page < 4) return ERR_PARAM;
  if (tag.selRes.sak != 0) return ERR_NOTSUPP;
  rfalNfcDevice selected;
  ReturnCode rc = selectA(p, tag, selected);
  if (rc == ERR_NONE) rc = nfc_.rfalT2TPollerWrite(page, data);
  return finish(rc);
}
ReturnCode RfalProductReader::systemInfoV(const RfalAntennaProfile &p, const uint8_t uid[8], uint8_t *out, uint16_t cap, uint16_t &len) {
  len = 0;
  if (!uid || !out || !cap) return ERR_PARAM;
  ReturnCode rc = start(p, true);
  if (rc == ERR_NONE) rc = nfc_.rfalNfcvPollerGetSystemInformation(RFAL_NFCV_REQ_FLAG_DEFAULT, uid, out, cap, &len);
  return finish(rc);
}
ReturnCode RfalProductReader::readBlockV(const RfalAntennaProfile &p, const uint8_t uid[8], uint16_t block, uint8_t *out, uint16_t cap, uint16_t &len) {
  len = 0;
  if (!uid || !out || !cap) return ERR_PARAM;
  ReturnCode rc = start(p, true);
  if (rc == ERR_NONE) rc = block <= 255 ? nfc_.rfalNfcvPollerReadSingleBlock(RFAL_NFCV_REQ_FLAG_DEFAULT, uid, block, out, cap, &len)
    : nfc_.rfalNfcvPollerExtendedReadSingleBlock(RFAL_NFCV_REQ_FLAG_DEFAULT, uid, block, out, cap, &len);
  return finish(rc);
}
ReturnCode RfalProductReader::writeBlockV(const RfalAntennaProfile &p, const uint8_t uid[8], uint16_t block, const uint8_t *data, uint8_t len, bool option) {
  if (!uid || !data || !len || len > RFAL_NFCV_MAX_BLOCK_LEN) return ERR_PARAM;
  uint8_t flags = RFAL_NFCV_REQ_FLAG_DEFAULT | (option ? RFAL_NFCV_REQ_FLAG_OPTION : 0);
  ReturnCode rc = start(p, true);
  if (rc == ERR_NONE) rc = block <= 255 ? nfc_.rfalNfcvPollerWriteSingleBlock(flags, uid, block, data, len)
    : nfc_.rfalNfcvPollerExtendedWriteSingleBlock(flags, uid, block, data, len);
  return finish(rc);
}
