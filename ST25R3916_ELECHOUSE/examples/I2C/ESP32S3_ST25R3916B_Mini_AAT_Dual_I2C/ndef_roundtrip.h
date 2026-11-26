#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <esp_random.h>
#include <ndef_class.h>
#include <rfal_product.h>
#include "board_config.h"

// Exact-ID NDEF operations. NRANDOM leaves new data on the tag without a backup.
// The separate PREP/RUN legacy flow journals and restores its original message.
class NdefRoundTrip {
 public:
  NdefRoundTrip(RfalRfST25R3916Class &rf, RfalNfcClass &nfc, RfalProductReader &p)
      : rf_(rf), nfc_(nfc), cards_(p), ndef_(&nfc) {}
  void begin() {
    if (!prefs_.begin("v3-ndef", false)) { invalid_=true; status(); return; }
    if (prefs_.isKey("pending")) {
      if (prefs_.getBytesLength("pending")!=sizeof(saved_) ||
          prefs_.getBytes("pending", &saved_, sizeof(saved_))!=sizeof(saved_) || !valid()) invalid_=true;
      else prepared_=pending_=true;
    }
    status();
  }
  bool active() const { return prepared_ || pending_ || invalid_; }
  bool lastPassed() const { return lastPassed_; }
  bool lastWriteAttempted() const { return lastWrite_; }
  void status() {
    if (invalid_) { Serial.println("NDEF_INVALID_JOURNAL"); return; }
    if (!active()) { Serial.println("NDEF_IDLE"); return; }
    Serial.printf("NDEF_BACKUP token=%08lX ant=%c tech=%c uid=",saved_.token,'A'+saved_.antenna,saved_.tech);
    hex(saved_.uid,saved_.uidLen);
    Serial.printf(" len=%u drive=%u original=", saved_.length,saved_.drive);
    if (saved_.length) hex(saved_.original,saved_.length); else Serial.print('-');
    Serial.print(" test="); hex(test_,sizeof(test_)); Serial.printf(" pending=%u\n",pending_);
  }
  // Keep activation/field unchanged from selection through readback (Type 4B PUPI
  // need not survive another activation). Only NDEF metadata is read before write.
  bool randomWriteRead(const char *line, uint8_t drive, int8_t writeAmCode=-1, int8_t openAmCode=-1,
                       uint8_t finalDelayMs=0) {
    lastPassed_=lastWrite_=selectAnyB_=false;
    if(active()) { Serial.println("NDEF_DIRECT_ERROR reason=TRANSACTION_ACTIVE"); return false; }
    char ant=0,tech=0,uid[24]={},extra=0;
    if(sscanf(line,"NRANDOM %c %c %23s %c",&ant,&tech,uid,&extra)!=3 ||
       (ant!='A'&&ant!='B') || (tech!='A'&&tech!='B'&&tech!='V')) {
      Serial.println("NDEF_DIRECT_ERROR reason=SYNTAX"); return false;
    }
    size_t len=strlen(uid);
    const bool anyB=tech=='B'&&!strcmp(uid,"AUTO");
    if((tech=='A'&&len!=8&&len!=14&&len!=20) || (tech=='B'&&!anyB&&len!=8) || (tech=='V'&&len!=16)) {
      Serial.println("NDEF_DIRECT_ERROR reason=UID_LENGTH"); return false;
    }
    saved_={}; saved_.antenna=ant-'A'; saved_.tech=tech; saved_.drive=drive; saved_.uidLen=anyB?4:len/2;
    for(size_t i=0;!anyB&&i<len/2;++i) {
      int hi=nibble(uid[i*2]),lo=nibble(uid[i*2+1]);
      if(hi<0||lo<0) { Serial.println("NDEF_DIRECT_ERROR reason=UID_HEX"); return false; }
      saved_.uid[i]=(hi<<4)|lo;
    }
    ndefInfo info={};
    selectAnyB_=anyB;
    const bool opened=open(info,writeAmCode>=0,openAmCode); selectAnyB_=false;
    if(!opened) { close(); Serial.println("NDEF_DIRECT_ERROR reason=OPEN_OR_NDEF_MAPPING"); return false; }
    if(anyB) for(uint8_t i=0;i<4;++i) snprintf(uid+i*2,sizeof(uid)-i*2,"%02X",saved_.uid[i]);
    uint8_t random[16]={},pattern[39]={0xD1,0x01,0x23,0x54,0x02,'e','n'},readback[512]={};
    esp_fill_random(random,sizeof(random));
    const char digits[]="0123456789ABCDEF";
    for(size_t i=0;i<sizeof(random);++i) { pattern[7+i*2]=digits[random[i]>>4]; pattern[8+i*2]=digits[random[i]&15]; }
    if((info.state!=NDEF_STATE_READWRITE&&info.state!=NDEF_STATE_INITIALIZED) || sizeof(pattern)>info.areaAvalableSpaceLen) {
      Serial.printf("NDEF_DIRECT_ERROR reason=READ_ONLY_OR_CAPACITY state=%u capacity=%lu required=%u\n",
        info.state,info.areaAvalableSpaceLen,unsigned(sizeof(pattern))); close(); return true;
    }
    Serial.printf("NDEF_DIRECT_WRITE ant=%c tech=%c uid=%s len=%u random_bytes=%u backup=0 restore=0 data=",
      ant,tech,uid,unsigned(sizeof(pattern)),unsigned(sizeof(random)));
    hex(pattern,sizeof(pattern)); Serial.println();
    lastWrite_=true;
    const ReturnCode writeRc=writeAmCode>=0 ? writeTypeB(info,pattern,sizeof(pattern),writeAmCode,finalDelayMs) :
      ndef_.ndefPollerWriteRawMessage(pattern,sizeof(pattern));
    // Refresh NLEN and the selected NDEF file in the same ISO-DEP session.
    ndefInfo after={}; uint32_t got=0;
    const ReturnCode detectRc=ndef_.ndefPollerNdefDetect(&after);
    ReturnCode readRc=detectRc;
    if(detectRc==ERR_NONE) {
      readRc=after.messageLen>sizeof(readback)?ERR_PARAM:
        ndef_.ndefPollerReadRawMessage(readback,sizeof(readback),&got);
    }
    const bool matched=readRc==ERR_NONE&&got==sizeof(pattern)&&!memcmp(pattern,readback,sizeof(pattern));
    lastPassed_=matched&&writeRc==ERR_NONE;
    Serial.printf("NDEF_DIRECT_RESULT ant=%c tech=%c uid=%s write_rc=%u read_rc=%u len=%lu match=%u status=%s written=",
      ant,tech,uid,writeRc,readRc,got,matched,matched?(writeRc==ERR_NONE?"PASS":"MATCH_WRITE_ERROR"):"FAIL");
    hex(pattern,sizeof(pattern)); Serial.print(" readback=");
    if(readRc==ERR_NONE&&got) hex(readback,got); else Serial.print('-'); Serial.println();
    close(); return true;
  }
  void command(const char *line, uint8_t drive) {
    selectAnyB_=false;
    char verb[12]={}, ant=0, tech=0, uid[24]={}, token[12]={}, extra=0;
    if (sscanf(line,"%11s",verb)!=1) return;
    if (!strcmp(verb,"NSTATUS")) { status(); return; }
    if (invalid_) { status(); return; }
    if (!strcmp(verb,"NCANCEL")) {
      if (pending_) Serial.println("NDEF_ERROR reason=RESTORE_REQUIRED");
      else { prepared_=false; status(); }
      return;
    }
    if (!strcmp(verb,"NREAD") || !strcmp(verb,"NPREP")) {
      if (active()) { Serial.println("NDEF_ERROR reason=TRANSACTION_ACTIVE"); return; }
      if (sscanf(line,"%11s %c %c %23s %c",verb,&ant,&tech,uid,&extra)!=4 ||
          (ant!='A'&&ant!='B') || (tech!='A'&&tech!='B'&&tech!='V')) {
        Serial.println("NDEF_ERROR reason=SYNTAX"); return;
      }
      saved_={}; saved_.magic=0x4E563331; saved_.token=esp_random();
      saved_.antenna=ant-'A'; saved_.tech=tech; saved_.drive=drive;
      size_t len=strlen(uid);
      if ((tech=='A' && len!=8 && len!=14 && len!=20) ||
          (tech=='B' && len!=8) || (tech=='V' && len!=16)) {
        Serial.println("NDEF_ERROR reason=UID_LENGTH"); return;
      }
      saved_.uidLen=len/2;
      for (size_t i=0;i<len/2;++i) {
        int hi=nibble(uid[i*2]),lo=nibble(uid[i*2+1]);
        if(hi<0||lo<0) { Serial.println("NDEF_ERROR reason=UID_HEX"); return; }
        saved_.uid[i]=(hi<<4)|lo;
      }
      ndefInfo info={}; uint32_t received=0;
      bool ok=open(info) && info.messageLen<=sizeof(saved_.original);
      if(ok) ok=read(saved_.original,received,info);
      if(ok) saved_.length=received;
      bool writable=ok && (info.state==NDEF_STATE_READWRITE || info.state==NDEF_STATE_INITIALIZED) &&
                    sizeof(test_)<=info.areaAvalableSpaceLen;
      close();
      if(!ok) { Serial.println("NDEF_ERROR reason=BACKUP_READ"); return; }
      Serial.printf("NDEF_READ len=%lu writable=%u data=",received,writable);
      if(received) hex(saved_.original,received); else Serial.print('-'); Serial.println();
      if(!strcmp(verb,"NPREP")) {
        if(!writable) { Serial.println("NDEF_ERROR reason=READ_ONLY_OR_CAPACITY"); return; }
        saved_.checksum=checksum(); prepared_=true; status();
      }
      return;
    }
    if (sscanf(line,"%11s %11s %c",verb,token,&extra)!=2 || strlen(token)!=8 ||
        !prepared_ || strtoul(token,nullptr,16)!=saved_.token) {
      Serial.println("NDEF_ERROR reason=TOKEN_OR_STATE"); return;
    }
    if(!strcmp(verb,"NRUN") && !pending_) {
      uint8_t check[512]={}; uint32_t len=0; ndefInfo info={};
      bool ok=open(info) && read(check,len,info) && len==saved_.length && !memcmp(check,saved_.original,len);
      close();
      if(!ok) { Serial.println("NDEF_RESULT status=PRECHECK_FAILED pending=0"); prepared_=false; return; }
      saved_.checksum=checksum(); Saved verify={};
      ok=prefs_.putBytes("pending",&saved_,sizeof(saved_))==sizeof(saved_) &&
         prefs_.getBytes("pending",&verify,sizeof(verify))==sizeof(verify) && !memcmp(&saved_,&verify,sizeof(verify));
      pending_=prefs_.isKey("pending");
      if(!ok) { invalid_=pending_; Serial.println("NDEF_ERROR reason=JOURNAL_FAILED"); return; }
      // No early return after this point: even a failed write can modify the tag.
      bool wrote=writeMessage(test_,sizeof(test_),"TEST_WRITE");
      bool match=verifyMessage(test_,sizeof(test_),"TEST_READ");
      bool restored=restore();
      Serial.printf("NDEF_RESULT token=%08lX status=%s write_ok=%u test_match=%u restore_match=%u pending=%u\n",
        saved_.token, !restored?"RESTORE_REQUIRED":wrote&&match?"PASS":"FAIL_RESTORED",wrote,match,restored,pending_);
    } else if(!strcmp(verb,"NRESTORE") && pending_) {
      bool ok=restore(); Serial.printf("NDEF_RECOVERY token=%08lX restore_match=%u pending=%u\n",saved_.token,ok,pending_);
    } else Serial.println("NDEF_ERROR reason=COMMAND_OR_PENDING");
  }
 private:
  struct __attribute__((packed)) Saved {
    uint32_t magic,token;
    uint8_t antenna,tech,drive,uidLen,uid[10];
    uint16_t length;
    uint8_t original[512];
    uint32_t checksum;
  } saved_={};
  uint32_t checksum() const {
    uint32_t h=2166136261UL; auto *b=reinterpret_cast<const uint8_t*>(&saved_);
    for(size_t i=0;i<offsetof(Saved,checksum);++i) h=(h^b[i])*16777619UL;
    return h;
  }
  bool valid() const {
    return saved_.magic==0x4E563331 && saved_.checksum==checksum() && saved_.antenna<2 &&
      saved_.drive<=15 && saved_.length<=512 &&
      ((saved_.tech=='A'&&(saved_.uidLen==4||saved_.uidLen==7||saved_.uidLen==10)) ||
       (saved_.tech=='B'&&saved_.uidLen==4)||(saved_.tech=='V'&&saved_.uidLen==8));
  }
  static int nibble(char c) {
    if(c>='0'&&c<='9') return c-'0'; if(c>='a'&&c<='f') return c-'a'+10;
    if(c>='A'&&c<='F') return c-'A'+10; return -1;
  }
  static void hex(const uint8_t *b,size_t n) { for(size_t i=0;i<n;++i) Serial.printf("%02X",b[i]); }
  bool matches(const rfalNfcDevice &d) {
    if(selectAnyB_) return d.type==RFAL_NFC_LISTEN_TYPE_NFCB;
    // nfcid/nfcidLen are assigned only during activation, after POLL_SELECT.
    const uint8_t *id=nullptr; uint8_t length=0;
    if(saved_.tech=='A' && d.type==RFAL_NFC_LISTEN_TYPE_NFCA) { id=d.dev.nfca.nfcId1; length=d.dev.nfca.nfcId1Len; }
    if(saved_.tech=='B' && d.type==RFAL_NFC_LISTEN_TYPE_NFCB) { id=d.dev.nfcb.sensbRes.nfcid0; length=4; }
    if(saved_.tech=='V' && d.type==RFAL_NFC_LISTEN_TYPE_NFCV) { id=d.dev.nfcv.InvRes.UID; length=8; }
    if(!id || length!=saved_.uidLen) return false;
    for(uint8_t i=0;i<length;++i)
      if(id[saved_.tech=='V'?length-1-i:i]!=saved_.uid[i]) return false;
    return true;
  }
  void close() {
    if(nfc_.rfalNfcGetState()>RFAL_NFC_STATE_IDLE) nfc_.rfalNfcDeactivate(false);
    cards_.fieldOff();
  }
  bool open(ndefInfo &info,bool typeB106Only=false,int8_t openAmCode=-1) {
    close(); delay(BoardConfig::FIELD_OFF_MS);
    auto p=saved_.antenna?RfalAntennaProfile::dualB():RfalAntennaProfile::dualA();
    p.disableAat=BoardConfig::DISABLE_AAT; p.driverResistance=saved_.drive;
    ReturnCode rc=cards_.apply(p);
    rfalNfcDiscoverParam param={};
    param.compMode=RFAL_COMPLIANCE_MODE_NFC; param.devLimit=RFAL_NFC_MAX_DEVICES;
    param.notifyCb=[](rfalNfcState) {}; // Expose POLL_SELECT for exact-ID selection.
    param.nfcfBR=RFAL_BR_212; param.ap2pBR=RFAL_BR_424; param.totalDuration=1000;
    param.techs2Find=saved_.tech=='A'?RFAL_NFC_POLL_TECH_A:saved_.tech=='B'?RFAL_NFC_POLL_TECH_B:RFAL_NFC_POLL_TECH_V;
    param.nfcB106Only=typeB106Only;
    if(rc==ERR_NONE) rc=nfc_.rfalNfcDiscover(&param);
    uint32_t started=millis();
    while(rc==ERR_NONE && millis()-started<2500) {
      nfc_.rfalNfcWorker();
      rc=cards_.verify(p); if(rc!=ERR_NONE) break;
      if(nfc_.rfalNfcGetState()==RFAL_NFC_STATE_POLL_SELECT) {
        rfalNfcDevice *list=nullptr; uint8_t count=0;
        rc=nfc_.rfalNfcGetDevicesFound(&list,&count); bool found=false;
        if(selectAnyB_&&(rc!=ERR_NONE||count!=1)) {
          Serial.printf("NDEF_DIRECT_ERROR reason=TYPEB_REQUIRES_SINGLE_CARD count=%u\n",count);
          rc=ERR_NOTFOUND; break;
        }
        if(rc==ERR_NONE) for(uint8_t i=0;i<count;++i) if(matches(list[i])) { rc=nfc_.rfalNfcSelect(i); found=true; break; }
        if(!found) { rc=ERR_NOTFOUND; break; }
      }
      if(nfc_.rfalNfcGetState()==RFAL_NFC_STATE_ACTIVATED) {
        rfalNfcDevice *dev=nullptr; rc=nfc_.rfalNfcGetActiveDevice(&dev);
        if(rc==ERR_NONE && dev && matches(*dev)) {
          if(selectAnyB_) {
            rfalNfcDevice *list=nullptr; uint8_t count=0;
            rc=nfc_.rfalNfcGetDevicesFound(&list,&count);
            if(rc!=ERR_NONE||count!=1) { rc=ERR_NOTFOUND; break; }
            memcpy(saved_.uid,dev->dev.nfcb.sensbRes.nfcid0,4);
          }
          // RFAL stores listen-type records here; initialize the standard mapping.
          if(typeB106Only&&(dev->dev.nfcb.sensbRes.protInfo.FsciProType&RFAL_NFCB_SENSB_RES_PROTO_ISO_MASK))
            Serial.printf("TYPEB_LINK brc=%02X tx_rate_code=%u rx_rate_code=%u fwi=%u\n",
            dev->dev.nfcb.sensbRes.protInfo.BRC,dev->proto.isoDep.info.DRI,
            dev->proto.isoDep.info.DSI,dev->proto.isoDep.info.FWI);
          if(openAmCode>=0) rc=rf_.st25r3916ChangeRegisterBits(ST25R3916_REG_TX_DRIVER,
            ST25R3916_REG_TX_DRIVER_am_mod_mask,uint8_t(openAmCode)<<4);
          if(rc==ERR_NONE) rc=ndef_.ndefPollerContextInitialization(dev);
          if(rc==ERR_NONE) rc=ndef_.ndefPollerNdefDetect(&info);
          Serial.printf("NDEF_OPEN ant=%c tech=%c rc=%u state=%u len=%lu capacity=%lu\n",
            'A'+saved_.antenna,saved_.tech,rc,info.state,info.messageLen,info.areaAvalableSpaceLen);
          return rc==ERR_NONE;
        }
        rc=ERR_NOTFOUND; break;
      }
      delay(1);
    }
    Serial.printf("NDEF_OPEN_ERROR rc=%u\n",rc==ERR_NONE?ERR_TIMEOUT:rc); return false;
  }
  bool read(uint8_t *data,uint32_t &len,const ndefInfo &info) {
    len=0; if(info.messageLen>512) return false;
    return !info.messageLen || ndef_.ndefPollerReadRawMessage(data,512,&len)==ERR_NONE;
  }
  ReturnCode writeTypeB(const ndefInfo &info,const uint8_t *data,uint32_t len,uint8_t amCode,uint8_t finalDelayMs) {
    ReturnCode rc=rf_.st25r3916ChangeRegisterBits(ST25R3916_REG_TX_DRIVER,
      ST25R3916_REG_TX_DRIVER_am_mod_mask,amCode<<4);
    if(rc!=ERR_NONE) {
      Serial.printf("TYPEB_WRITE_STEP phase=SET_AM rc=%u\n",rc);
      return rc;
    }
    rc=ndef_.ndefPollerBeginWriteMessage(len);
    Serial.printf("TYPEB_WRITE_STEP phase=CLEAR_LENGTH rc=%u\n",rc);
    if(rc!=ERR_NONE) return rc;
    const uint32_t offset=info.areaLen-info.areaAvalableSpaceLen;
    rc=ndef_.ndefPollerWriteBytes(offset,data,len);
    Serial.printf("TYPEB_WRITE_STEP phase=WRITE_DATA rc=%u\n",rc);
    if(rc!=ERR_NONE) return rc;
    if(finalDelayMs) delay(finalDelayMs);
    rc=ndef_.ndefPollerEndWriteMessage(len);
    Serial.printf("TYPEB_WRITE_STEP phase=SET_LENGTH rc=%u\n",rc);
    return rc;
  }
  bool writeMessage(const uint8_t *data,uint32_t len,const char *stage) {
    ndefInfo info={}; bool ready=open(info);
    ReturnCode rc=ready?ndef_.ndefPollerWriteRawMessage(data,len):ERR_WRONG_STATE;
    Serial.printf("NDEF_STEP phase=%s rc=%u\n",stage,rc); close(); return rc==ERR_NONE;
  }
  bool verifyMessage(const uint8_t *data,uint32_t len,const char *stage) {
    uint8_t check[512]={}; uint32_t got=0; ndefInfo info={};
    bool ok=open(info)&&read(check,got,info)&&got==len&&!memcmp(data,check,len);
    Serial.printf("NDEF_STEP phase=%s match=%u len=%lu data=",stage,ok,got);
    if(got) hex(check,got); else Serial.print('-'); Serial.println(); close(); return ok;
  }
  bool restore() {
    for(uint8_t i=0;i<3;++i) {
      writeMessage(saved_.original,saved_.length,"RESTORE_WRITE");
      if(verifyMessage(saved_.original,saved_.length,"RESTORE_READ")) {
        if(!prefs_.remove("pending") || prefs_.isKey("pending")) return false;
        pending_=prepared_=false; return true;
      }
    }
    return false;
  }
  const uint8_t test_[14]={0xD1,0x01,0x0A,0x54,0x02,0x65,0x6E,'V','3','_','T','E','S','T'};
  RfalRfST25R3916Class &rf_;
  RfalNfcClass &nfc_;
  RfalProductReader &cards_;
  NdefClass ndef_;
  Preferences prefs_;
  bool invalid_=false,prepared_=false,pending_=false;
  bool selectAnyB_=false,lastPassed_=false,lastWrite_=false;
};
