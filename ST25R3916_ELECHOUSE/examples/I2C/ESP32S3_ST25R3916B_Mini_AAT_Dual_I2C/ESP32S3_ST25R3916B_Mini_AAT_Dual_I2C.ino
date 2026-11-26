/* ST25R3916B Mini AAT dual-antenna write/read test over I2C.
   See README.md for the 40 cm antenna wiring and build instructions.
   Automatic testing overwrites data. Use expendable writable tags.
*/
#if (!defined(RFAL_DUAL_AAT) || RFAL_DUAL_AAT != 1) && \
    (!defined(RFAL_V3_DUAL_AAT) || RFAL_V3_DUAL_AAT != 1)
#error "Build with RFAL_DUAL_AAT=1 as shown in the example README."
#endif

#include <Arduino.h>
#include <Wire.h>
#include <rfal_product.h>
#include <rfal_nfc.h>
#include "board_config.h"
#include "status_leds.h"
#include "dual_aat.h"
#include "block_roundtrip.h"
#include "ndef_roundtrip.h"
#include "auto_presence.h"
#include "led_feedback.h"

using namespace BoardConfig;
RfalRfST25R3916Class reader(&Wire,IRQ_PIN);
RfalNfcClass nfc(&reader);
RfalProductReader cards(reader,nfc);
DualAat aat(reader,cards);
BlockRoundTrip blockTest(cards);
NdefRoundTrip ndefTest(reader,nfc,cards);
S3StatusLeds statusLeds;
AutoPresence autoPresence;
enum class AatBootState : uint8_t { Checking, Pass, Fail };
AatBootState aatBootState=AatBootState::Checking;
bool presentA=false,presentB=false,aatBlue=false;
bool testPassed[2]={},testFailed[2]={};
volatile bool indicatorA=false,indicatorB=false,indicatorBlue=false,ledServiceFault=false;
volatile uint8_t ledRequest=0;
TaskHandle_t ledTaskHandle=nullptr;
bool automaticTesting=true,cacheError[2]={};
uint32_t autoAttempts[2]={},autoPass[2]={},autoFail[2]={},autoUnsupported[2]={};
uint8_t antennaMask=3,protocolMask=7,drive=DEFAULT_DRIVE; // Start dual polling after hardware preflight.
struct TypeBProfile { uint8_t drive,dac,amCode; bool active; uint8_t finalDelayMs=0; };
TypeBProfile typeBProfiles[2]={{},{CN2_TYPE_B_DRIVE,CN2_TYPE_B_DAC,CN2_TYPE_B_AM_CODE,true}};
bool detailed=false,ready=false;
uint32_t rounds=0,lastStatus=0;
uint32_t visits[2]={},hits[2][4]={};

RfalAntennaProfile profile(uint8_t ant) {
  auto p=ant?RfalAntennaProfile::dualB():RfalAntennaProfile::dualA();
  p.driverResistance=drive; p.disableAat=DISABLE_AAT; return p;
}
void ledService(void *) {
  for(;;) {
    const auto frame=ledFeedbackFrame(ledRequest,millis());
    if(!statusLeds.set(frame.a,frame.b,frame.blue)) ledServiceFault=true;
    indicatorA=frame.a; indicatorB=frame.b; indicatorBlue=frame.blue;
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}
void refreshLeds() {
  if(ledServiceFault) fatal("LED RMT",ERR_IO);
  ledRequest=(presentA?(testFailed[0]?8:testPassed[0]?1:0):0)|
    (presentB?(testFailed[1]?16:testPassed[1]?2:0):0)|
    (aatBootState==AatBootState::Fail?LED_AAT_FAULT:(aatBlue?LED_AAT_READY:0));
}
void leds(bool a,bool b) {
  presentA=a; presentB=b;
  refreshLeds();
}
void showAatCompleted() {
  aatBlue=aatBootState==AatBootState::Pass&&aat.completed();
  refreshLeds();
}
void recordCardRead(uint8_t antenna) {
  aatBlue=false;
  if(antenna) leds(presentA,true); else leds(true,presentB);
}
void recordTestResult(uint8_t antenna,bool passed) {
  testPassed[antenna]=passed; testFailed[antenna]=!passed;
  recordCardRead(antenna);
}
void autoStatus() {
  Serial.printf("AUTO_MODE enabled=%u continuous=1 repeat_min_ms=%lu v_mode=block8 backup=0 restore=0\n",
    automaticTesting,AutoPresence::TEST_INTERVAL_MS);
  for(uint8_t ant=0;ant<2;++ant) {
    const auto &setting=typeBProfiles[ant];
    if(setting.active) {
      Serial.printf("TYPEB_PROFILE ant=%c drive=%u dac=%u write_am_code=%u",
        'A'+ant,setting.drive,setting.dac,setting.amCode);
      if(ant==0) Serial.printf(" final_delay_ms=%u",setting.finalDelayMs);
      Serial.println();
    } else Serial.printf("TYPEB_PROFILE ant=%c mode=AUTO drive=%u dac=%u\n",'A'+ant,drive,aat.value(ant));
  }
  for(uint8_t ant=0;ant<2;++ant)
    Serial.printf("AUTO_STATUS ant=%c attempts=%lu pass=%lu fail=%lu unsupported=%lu present=%u test_pass=%u test_fail=%u\n",
      'A'+ant,autoAttempts[ant],autoPass[ant],autoFail[ant],autoUnsupported[ant],ant?presentB:presentA,testPassed[ant],testFailed[ant]);
}
void hexBytes(const uint8_t *data,size_t n,bool reverse=false) {
  for(size_t i=0;i<n;++i) Serial.printf("%02X",data[reverse?n-1-i:i]);
}
void fatal(const char *where,ReturnCode rc) {
  if(ready) reader.rfalFieldOff();
  if(aatBootState==AatBootState::Checking) {
    aatBootState=AatBootState::Fail;
    Serial.println("AAT_BOOT status=FAIL");
  }
  ledRequest=aatBootState==AatBootState::Fail?LED_AAT_FAULT:0;
  if(!ledTaskHandle) (void)statusLeds.set(false,false);
  for(;;) { Serial.printf("FATAL %s rc=%u; check host wiring, 5 V and I2C mode; reset to retry\n",where,rc); delay(2000); }
}
void check(ReturnCode rc,const char *where) { if(rc!=ERR_NONE) fatal(where,rc); }
void off() { check(cards.fieldOff(),"RF off readback"); }
void status() {
  uint8_t io=0,io2=0,tx=0,atA=0,atB=0,op=0;
  check(reader.st25r3916ReadRegister(ST25R3916_REG_IO_CONF1,&io),"IO1");
  check(reader.st25r3916ReadRegister(ST25R3916_REG_IO_CONF2,&io2),"IO2");
  check(reader.st25r3916ReadRegister(ST25R3916_REG_TX_DRIVER,&tx),"TX");
  check(reader.st25r3916ReadRegister(ST25R3916_REG_ANT_TUNE_A,&atA),"AAT_A");
  check(reader.st25r3916ReadRegister(ST25R3916_REG_ANT_TUNE_B,&atB),"AAT_B");
  check(reader.st25r3916ReadRegister(ST25R3916_REG_OP_CONTROL,&op),"OP");
  Serial.printf("STATUS ms=%lu rounds=%lu antennas=%u protocols=%u drive=%u i2c=%lu IRQ=%d IO1=%02X IO2=%02X TX=%02X OP=%02X AAT_A=%02X AAT_B=%02X\n",
    millis(),rounds,antennaMask,protocolMask,drive,Wire.getClock(),digitalRead(IRQ_PIN),io,io2,tx,op,atA,atB);
  for(int a=0;a<2;++a) Serial.printf("COUNTS ant=%c visits=%lu hits_A=%lu hits_B=%lu hits_V=%lu hits_F=%lu\n",'A'+a,visits[a],hits[a][0],hits[a][1],hits[a][2],hits[a][3]);
  Serial.printf("LEDS pin=%d aat_rgb_blue=%u A_discrete=%u B_rgb_green=%u card_present_A=%u card_present_B=%u\n",
    LED_PIN,indicatorBlue,indicatorA,indicatorB,presentA,presentB);
  Serial.printf("AAT_BOOT status=%s\n",aatBootState==AatBootState::Pass?"PASS":
    aatBootState==AatBootState::Fail?"FAIL":"CHECKING");
  autoStatus();
  aat.status();
  blockTest.status(); ndefTest.status();
}
void printTag(uint8_t ant,const char *tech,const uint8_t *uid,uint8_t len,bool reverse=false) {
  Serial.printf("UID="); hexBytes(uid,len,reverse);
  Serial.printf(" %c(RFO%u) %s\n",'A'+ant,ant?1:2,tech);
}
ReturnCode startOther(uint8_t ant,bool f,uint8_t pollDrive) {
  off(); delay(FIELD_OFF_MS);
  auto p=profile(ant);
  p.driverResistance=pollDrive;
  ReturnCode rc=f?nfc.rfalNfcfPollerInitialize(RFAL_BR_212):nfc.rfalNfcbPollerInitialize();
  if(rc==ERR_NONE) rc=cards.apply(p);
  if(rc==ERR_NONE) rc=reader.rfalFieldOnAndStartGT();
  if(rc==ERR_NONE) rc=cards.verify(p);
  return rc;
}
bool runNdefTest(const char *command,char ant,char tech) {
  const uint8_t antenna=ant=='B';
  const auto &setting=typeBProfiles[antenna];
  if((ant!='A'&&ant!='B')||tech!='B'||!setting.active) return ndefTest.randomWriteRead(command,drive);

  const uint8_t oldDac=aat.value(antenna);
  uint8_t oldTx=0;
  check(reader.st25r3916ReadRegister(ST25R3916_REG_TX_DRIVER,&oldTx),"Type B TX setup");
  if(oldDac!=setting.dac) check(aat.setForProbe(antenna,setting.dac),"Type B DAC setup");
  // The CN3 diagnostic applies ASK to the first NDEF command as well as writing.
  const int8_t openAmCode=antenna==0?setting.amCode:-1;
  const bool ran=ndefTest.randomWriteRead(command,setting.drive,setting.amCode,openAmCode,setting.finalDelayMs);
  off();
  check(reader.st25r3916ChangeRegisterBits(ST25R3916_REG_TX_DRIVER,
    ST25R3916_REG_TX_DRIVER_am_mod_mask,oldTx&ST25R3916_REG_TX_DRIVER_am_mod_mask),"Type B AM restore");
  if(oldDac!=setting.dac) check(aat.setForProbe(antenna,oldDac),"Type B DAC restore");
  check(cards.apply(profile(antenna)),"Type B drive restore");
  return ran;
}
void automaticCard(uint8_t ant,char tech,char kind,const uint8_t *id,uint8_t length,bool reverse=false) {
  if(!automaticTesting||blockTest.active()||ndefTest.active()) return;
  auto *entry=autoPresence.observe(ant,tech,id,length,millis());
  if(!entry) { cacheError[ant]=true; Serial.printf("AUTO_ERROR ant=%c reason=CACHE_FULL_OR_ID\n",'A'+ant); return; }
  if(!autoPresence.startAttempt(*entry,millis())) return;
  ++autoAttempts[ant]; aatBlue=false; refreshLeds();
  char uid[21]={},command[80]={};
  for(uint8_t i=0;i<length;++i) snprintf(uid+i*2,sizeof(uid)-i*2,"%02X",id[reverse?length-1-i:i]);
  Serial.printf("AUTO_BEGIN ant=%c tech=%c kind=%c uid=%s backup=0 restore=0\n",
    'A'+ant,tech,kind,uid);
  bool passed=false;
  if(kind=='C') {
    snprintf(command,sizeof(command),"RANDOM %c C %s",'A'+ant,uid);
    passed=randomClassicTest(command);
  } else if(kind=='V') {
    passed=blockTest.automaticV('A'+ant,uid,drive);
    check(aat.verify(),"AAT retained after automatic ISO15693 test");
  } else if(kind=='N') {
    // A Type B PUPI can change when discovery resets the field. Activate the
    // sole Type B device and keep that session for the complete write/read.
    snprintf(command,sizeof(command),"NRANDOM %c %c %s",'A'+ant,tech,tech=='B'?"AUTO":uid);
    passed=runNdefTest(command,'A'+ant,tech)&&ndefTest.lastPassed();
    check(aat.verify(),"AAT retained after automatic NDEF test");
  }
  const auto result=kind=='U'?AutoPresence::Result::Unsupported:
    passed?AutoPresence::Result::Pass:AutoPresence::Result::Fail;
  autoPresence.finish(*entry,result);
  if(kind=='U') ++autoUnsupported[ant]; else if(passed) ++autoPass[ant]; else ++autoFail[ant];
  Serial.printf("AUTO_RESULT ant=%c tech=%c kind=%c uid=%s status=%s continuous=1 iteration=%lu\n",'A'+ant,tech,kind,uid,
    kind=='U'?"UNSUPPORTED":passed?"PASS":"FAIL",autoAttempts[ant]);
}
void scan(uint8_t ant) {
  uint32_t started=micros(); ++visits[ant]; bool present=false;
  if(automaticTesting) { autoPresence.beginScan(ant); cacheError[ant]=false; }
  ReturnCode codes[4]={ERR_DISABLED,ERR_DISABLED,ERR_DISABLED,ERR_DISABLED};
  uint8_t counts[4]={};
  if(protocolMask&1) {
    rfalNfcaListenDevice tags[DEVICE_LIMIT]={};
    codes[0]=cards.scanA(profile(ant),tags,DEVICE_LIMIT,counts[0]);
    for(uint8_t i=0;i<counts[0]&&i<DEVICE_LIMIT;++i) {
      printTag(ant,"ISO14443A",tags[i].nfcId1,tags[i].nfcId1Len);
      if(detailed) Serial.printf("TYPE ant=%c SAK=%02X ATQA=%02X%02X\n",'A'+ant,tags[i].selRes.sak,tags[i].sensRes.anticollisionInfo,tags[i].sensRes.platformInfo);
      const char kind=tags[i].nfcId1Len==4&&(tags[i].selRes.sak==8||tags[i].selRes.sak==0x18)?'C':
        tags[i].type==RFAL_NFCA_T2T||tags[i].type==RFAL_NFCA_T4T?'N':'U';
      automaticCard(ant,'A',kind,tags[i].nfcId1,tags[i].nfcId1Len);
    }
  }
  if(protocolMask&2) {
    const auto &setting=typeBProfiles[ant];
    const bool customTypeB=setting.active&&automaticTesting;
    const uint8_t oldDac=aat.value(ant);
    if(customTypeB&&oldDac!=setting.dac) check(aat.setForProbe(ant,setting.dac),"Type B poll DAC setup");
    rfalNfcbListenDevice tags[DEVICE_LIMIT]={};
    codes[1]=startOther(ant,false,customTypeB?setting.drive:drive);
    if(codes[1]==ERR_NONE) codes[1]=nfc.rfalNfcbPollerCollisionResolution(RFAL_COMPLIANCE_MODE_NFC,DEVICE_LIMIT,tags,&counts[1]);
    off();
    for(uint8_t i=0;i<counts[1]&&i<DEVICE_LIMIT;++i) {
      printTag(ant,"ISO14443B",tags[i].sensbRes.nfcid0,4);
      automaticCard(ant,'B',counts[1]==1?'N':'U',tags[i].sensbRes.nfcid0,4);
    }
    if(customTypeB) {
      if(oldDac!=setting.dac) check(aat.setForProbe(ant,oldDac),"Type B poll DAC restore");
      check(cards.apply(profile(ant)),"Type B poll drive restore");
    }
  }
  if(protocolMask&4) {
    rfalNfcvListenDevice tags[DEVICE_LIMIT]={};
    codes[2]=cards.scanV(profile(ant),tags,DEVICE_LIMIT,counts[2]);
    for(uint8_t i=0;i<counts[2]&&i<DEVICE_LIMIT;++i) {
      printTag(ant,"ISO15693",tags[i].InvRes.UID,8,true);
      automaticCard(ant,'V','V',tags[i].InvRes.UID,8,true);
    }
  }
  if(protocolMask&8) {
    rfalNfcfListenDevice tags[DEVICE_LIMIT]={};
    codes[3]=startOther(ant,true,drive);
    if(codes[3]==ERR_NONE) codes[3]=nfc.rfalNfcfPollerCheckPresence(); // Refresh greedy-poll cache on this antenna.
    if(codes[3]==ERR_NONE) codes[3]=nfc.rfalNfcfPollerCollisionResolution(RFAL_COMPLIANCE_MODE_NFC,DEVICE_LIMIT,tags,&counts[3]);
    off();
    for(uint8_t i=0;i<counts[3]&&i<DEVICE_LIMIT;++i) {
      printTag(ant,"NFC-F",tags[i].sensfRes.NFCID2,8);
      automaticCard(ant,'F','U',tags[i].sensfRes.NFCID2,8);
    }
  }
  for(uint8_t i=0;i<4;++i) {
    if(counts[i]) { ++hits[ant][i]; present=true; }
    if(codes[i]==ERR_IO||codes[i]==ERR_HW_MISMATCH) fatal("scan bus/profile",codes[i]);
  }
  off(); check(cards.verify(profile(ant)),"antenna verify");
  check(aat.verify(),"AAT values retained after protocol scan");
  if(present) aatBlue=false;
  if(automaticTesting) {
    autoPresence.endScan(ant,millis()); const auto result=autoPresence.summary(ant);
    testPassed[ant]=result.pass; testFailed[ant]=result.fail||cacheError[ant];
  }
  if(ant) leds(presentA,present); else leds(present,presentB);
  if(detailed) Serial.printf("SAMPLE ms=%lu ant=%c rc_A=%u count_A=%u rc_B=%u count_B=%u rc_V=%u count_V=%u rc_F=%u count_F=%u duration_us=%lu\n",
    millis(),'A'+ant,codes[0],counts[0],codes[1],counts[1],codes[2],counts[2],codes[3],counts[3],micros()-started);
}
bool parseHex(const char *text,uint8_t *out,size_t len,bool reverse=false) {
  if(strlen(text)!=2*len) return false;
  for(size_t i=0;i<len;++i) {
    char pair[3]={text[i*2],text[i*2+1],0}; char *end=nullptr;
    unsigned long value=strtoul(pair,&end,16); if(end!=pair+2||!isxdigit(pair[0])||!isxdigit(pair[1])) return false;
    out[reverse?len-1-i:i]=value;
  }
  return true;
}
void readCard(const char *line) {
  char ant=0,kind=0,uid[24]={},extra=0;
  if(sscanf(line,"READ %c %c %23s %c",&ant,&kind,uid,&extra)!=3 || (ant!='A'&&ant!='B')) { Serial.println("READ_ERROR syntax=READ_ant_C/T/V_uid"); return; }
  auto p=profile(ant-'A'); ReturnCode rc=ERR_PARAM; uint8_t data[64]={}; uint16_t len=0;
  Wire.setClock(400000);
  if(kind=='C'||kind=='T') {
    uint8_t id[10]={}; size_t idlen=strlen(uid)/2;
    if((idlen==4||idlen==7||idlen==10)&&parseHex(uid,id,idlen)) {
      rfalNfcaListenDevice tags[8]={}; uint8_t count=0;
      rc=cards.scanA(p,tags,8,count); bool found=false;
      for(uint8_t i=0;i<count;++i) if(tags[i].nfcId1Len==idlen&&!memcmp(tags[i].nfcId1,id,idlen)) {
        found=true;
        if(kind=='C') { const uint8_t key[6]={255,255,255,255,255,255}; rc=cards.readClassic(p,tags[i],4,key,data); len=rc==ERR_NONE?16:0; }
        else rc=cards.readType2(p,tags[i],4,data,len);
        break;
      }
      if(!found) rc=ERR_NOTFOUND;
    }
  } else if(kind=='V') {
    uint8_t id[8]={};
    if(parseHex(uid,id,8,true)) rc=cards.readBlockV(p,id,8,data,sizeof(data),len);
  }
  off(); Wire.setClock(I2C_HZ);
  Serial.printf("READ_RESULT ant=%c kind=%c uid=%s block_or_page=%u rc=%u len=%u data=",ant,kind,uid,kind=='V'?8:4,rc,len);
  if(rc==ERR_NONE) hexBytes(data,len); Serial.println();
  if(rc==ERR_NONE) recordCardRead(ant-'A');
}
bool randomClassicTest(const char *line) {
  char ant=0,kind=0,uid[24]={},extra=0;
  uint8_t id[4]={};
  if(sscanf(line,"RANDOM %c %c %23s %c",&ant,&kind,uid,&extra)!=3 ||
      (ant!='A'&&ant!='B') || kind!='C' || !parseHex(uid,id,4)) {
    Serial.println("DIRECT_ERROR syntax=RANDOM_ant_C_4byteUID"); return false;
  }
  auto p=profile(ant-'A');
  rfalNfcaListenDevice tags[8]={}; uint8_t count=0;
  Wire.setClock(400000);
  ReturnCode scanRc=cards.scanA(p,tags,8,count);
  int selected=-1;
  for(uint8_t i=0;i<count&&i<8;++i) if(tags[i].nfcId1Len==4 &&
      !memcmp(tags[i].nfcId1,id,4) && (tags[i].selRes.sak==8||tags[i].selRes.sak==0x18)) { selected=i; break; }
  if(selected<0) {
    off(); Wire.setClock(I2C_HZ);
    Serial.printf("DIRECT_ERROR reason=TARGET_NOT_FOUND scan_rc=%u\n",scanRc); return false;
  }
  const uint8_t key[6]={255,255,255,255,255,255};
  uint8_t pattern[16]={},readback[16]={};
  esp_fill_random(pattern,sizeof(pattern));
  Serial.printf("DIRECT_WRITE ant=%c kind=C uid=%s block=4 drive=%u i2c_hz=400000 data=",ant,uid,drive);
  hexBytes(pattern,sizeof(pattern)); Serial.println(); Serial.flush();
  // Explicit user-selected destructive test: no original read, backup, NVS journal or restore.
  const ReturnCode writeRc=cards.writeClassic(p,tags[selected],4,key,pattern);
  ReturnCode readRc=ERR_TIMEOUT;
  for(uint8_t attempt=1;attempt<=3;++attempt) {
    readRc=cards.readClassic(p,tags[selected],4,key,readback);
    Serial.printf("DIRECT_READ attempt=%u rc=%u data=",attempt,readRc);
    if(readRc==ERR_NONE) hexBytes(readback,sizeof(readback)); Serial.println();
    if(readRc==ERR_NONE) break;
  }
  off(); Wire.setClock(I2C_HZ);
  check(aat.verify(),"AAT values retained after write/read");
  const bool matched=readRc==ERR_NONE&&!memcmp(pattern,readback,sizeof(pattern));
  Serial.printf("DIRECT_RESULT ant=%c kind=C uid=%s block=4 write_rc=%u read_rc=%u match=%u status=%s written=",
    ant,uid,writeRc,readRc,matched,matched?(writeRc==ERR_NONE?"PASS":"MATCH_WRITE_ERROR"):"FAIL");
  hexBytes(pattern,sizeof(pattern)); Serial.print(" readback=");
  if(readRc==ERR_NONE) hexBytes(readback,sizeof(readback)); else Serial.print('-'); Serial.println();
  const bool passed=matched&&writeRc==ERR_NONE;
  recordTestResult(ant-'A',passed); return passed;
}
void rfProbe(const char *line) {
  char ant=0,extra=0; unsigned dac=0,resistance=0,repeats=0;
  if(sscanf(line,"RFPROBE %c %u %u %u %c",&ant,&dac,&resistance,&repeats,&extra)!=4 ||
     (ant!='A'&&ant!='B') || dac>255 || resistance>15 || repeats<1 || repeats>20) {
    Serial.println("RFPROBE_ERROR syntax=RFPROBE_ant_dac0to255_drive0to15_repeats1to20"); return;
  }
  const uint8_t antenna=ant-'A',oldDac=aat.value(antenna),oldDrive=drive,oldProtocols=protocolMask;
  const bool oldDetails=detailed;
  const bool oldAutomatic=automaticTesting; automaticTesting=false;
  uint32_t before[2]={hits[antenna][0],hits[antenna][1]};
  drive=resistance; protocolMask=3; detailed=true;
  Serial.printf("RFPROBE_BEGIN ant=%c dac=%u drive=%u repeats=%u restore_dac=%u restore_drive=%u card_writes=0\n",
    ant,dac,drive,repeats,oldDac,oldDrive);
  ReturnCode rc=aat.setForProbe(antenna,dac);
  uint8_t amp=0,phase=0;
  if(rc==ERR_NONE) rc=aat.measureForProbe(antenna,drive,amp,phase);
  if(rc==ERR_NONE) for(unsigned i=0;i<repeats;++i) scan(antenna);
  const ReturnCode restoreRc=aat.setForProbe(antenna,oldDac);
  drive=oldDrive; protocolMask=oldProtocols; detailed=oldDetails;
  automaticTesting=oldAutomatic;
  if(restoreRc!=ERR_NONE) fatal("RFPROBE restore",restoreRc);
  Serial.printf("RFPROBE_RESULT ant=%c dac=%u drive=%u repeats=%u rc=%u amp=%u phase=%u hits_A=%lu hits_B=%lu restored=1 card_writes=0\n",
    ant,dac,resistance,repeats,rc,amp,phase,hits[antenna][0]-before[0],hits[antenna][1]-before[1]);
}
void aatCommand(const char *line) {
  if(!strcmp(line,"AAT") || !strcmp(line,"AAT STATUS")) { aat.status(); return; }
  if(!strncmp(line,"AAT SET ",8)) {
    char ant=0,extra=0;
    unsigned dac=0;
    if(sscanf(line,"AAT SET %c %u %c",&ant,&dac,&extra)!=2||(ant!='A'&&ant!='B')||dac>255) {
      Serial.println("AAT_ERROR syntax=AAT_SET_A_or_B_DAC0to255"); return;
    }
    const ReturnCode rc=aat.setForProbe(ant-'A',uint8_t(dac));
    Serial.printf("AAT_SET ant=%c dac=%u rc=%u\n",ant,dac,rc);
    check(rc,"manual AAT DAC readback");
    return;
  }
  if(!strncmp(line,"AAT EVAL ",9)) {
    char ant=0,load[8]={},extra=0;
    const int fields=sscanf(line,"AAT EVAL %c %7s %c",&ant,load,&extra);
    if((fields!=1&&fields!=2)||(ant!='A'&&ant!='B')||
       (fields==2&&strcmp(load,"EMPTY")&&strcmp(load,"LOADED"))) {
      Serial.println("AAT_ERROR syntax=AAT_EVAL_A_or_B_OPTIONAL_EMPTY_or_LOADED"); return;
    }
    const ReturnCode rc=aat.evaluate(ant-'A',drive,fields==2?load:"UNKNOWN");
    Serial.printf("AAT_EVAL_COMMAND ant=%c rc=%u\n",ant,rc); return;
  }
  char ant=0,extra=0;
  if(sscanf(line,"AAT %c %c",&ant,&extra)!=1 || (ant!='A'&&ant!='B')) {
    Serial.println("AAT_ERROR syntax=AAT_A_or_B_or_STATUS"); return;
  }
  const ReturnCode rc=aat.tune(ant-'A',drive);
  Serial.printf("AAT_COMMAND ant=%c rc=%u\n",ant,rc);
  check(aat.verify(),"AAT command readback"); aat.status();
  showAatCompleted();
}
void help() {
  Serial.printf("a=both 1=A/CN3 2=B/CN2 s=stop t=details i=status d=drive%u/3/%u\n",DEFAULT_DRIVE,HIGH_DRIVE_PRESET);
  Serial.println("n=A v=A+V b=A+B+V f=A+B+V+F; default=A+B+V");
  Serial.println("Line commands: @READ A C/T/V UID; @PREP A C/V UID; @RUN TOKEN; @RESTORE TOKEN; @STATUS; @CANCEL");
  Serial.println("NDEF: @NREAD A A/B/V UID; @NPREP A A/B/V UID; @NRUN TOKEN; @NRESTORE TOKEN; @NSTATUS; @NCANCEL");
  Serial.println("First letter after command is antenna A/B, second is card protocol. PREP only reads; use PC backup tools before RUN.");
  Serial.println("Direct random write/read, no backup or restore: @RANDOM A C UID (Classic ordinary block4)");
  Serial.println("Direct random NDEF write/read: @NRANDOM A A/B/V UID (Type2/4A/4B/5 writable NDEF; first A/B is antenna)");
  Serial.println("Type B test: @TYPEB [A/B] DRIVE0..15 DAC0..255 AM_CODE0..15; default antenna B; @TYPEB A AUTO");
  Serial.println("For antenna A, append FINAL_DELAY_MS0..80 to wait with the field on before writing the NDEF length.");
  Serial.println("DEFAULT AUTO: repeat write -> readback -> compare, minimum 1s per card/antenna.");
  Serial.println("Automatic tests leave the test data on the card. ISO15693 uses block 8 without NDEF.");
  Serial.println("@AUTO STATUS; @AUTO RESET [A/B] clears results/timers for immediate retesting. Card removal is not needed between tests.");
  Serial.println("AAT: @AAT STATUS; @AAT A; @AAT B. Both channels self-test at boot.");
  Serial.println("Manual AAT test: @AAT SET A/B DAC0..255; use a/1/2 to resume polling.");
  Serial.println("AAT numeric measurement without retuning: @AAT EVAL A/B EMPTY/LOADED (load label supplied by operator)");
  Serial.println("Reader-only diagnostic: @RFPROBE A/B DAC0..255 DRIVE0..15 REPEATS1..20; restores settings, never writes cards.");
  Serial.println("LED: steady blue=AAT self-test PASS until card detection; blinking blue=AAT boot fault.");
  Serial.println("A ordinary/B RGB green: steady=write/read PASS, fast blink=FAIL/UNSUPPORTED, absent=off.");
}
void autoCommand(const char *line,uint8_t resumeMask) {
  if(!strcmp(line,"AUTO STATUS")) { autoStatus(); antennaMask=resumeMask; return; }
  char ant=0,extra=0;
  if(!strcmp(line,"AUTO RESET")) {
    for(uint8_t a=0;a<2;++a) { autoPresence.reset(a); testPassed[a]=testFailed[a]=false; }
  } else if(sscanf(line,"AUTO RESET %c %c",&ant,&extra)==1&&(ant=='A'||ant=='B')) {
    autoPresence.reset(ant-'A'); testPassed[ant-'A']=testFailed[ant-'A']=false;
  } else { Serial.println("AUTO_ERROR syntax=AUTO_STATUS_or_AUTO_RESET_optional_A_or_B"); return; }
  antennaMask=resumeMask?resumeMask:3;
  Serial.printf("AUTO_REARMED antenna=%c scan_mask=%u\n",ant?ant:'*',antennaMask);
}
void handleSerial() {
  static bool lineMode=false,overflow=false; static size_t used=0; static char line[100]={};
  while(Serial.available()) {
    char ch=Serial.read();
    if(lineMode) {
      if(ch=='\r') continue;
      if(ch!='\n') { if(used<sizeof(line)-1) line[used++]=ch; else overflow=true; continue; }
      lineMode=false; line[used]=0;
      if(overflow) { Serial.println("COMMAND_ERROR line_too_long"); continue; }
      if(!strcmp(line,"AUTO STATUS")) { autoStatus(); continue; }
      if(!strncmp(line,"TYPEB ",6)) {
        const char *args=line+6;
        uint8_t ant=1;
        if((args[0]=='A'||args[0]=='B')&&args[1]==' ') {
          ant=args[0]-'A';
          args+=2;
        }
        unsigned newDrive=0,newDac=0,newAmCode=0,finalDelay=0;
        if(blockTest.active()||ndefTest.active()) {
          Serial.println("COMMAND_ERROR transaction_active"); continue;
        }
        auto &setting=typeBProfiles[ant];
        if(ant==0&&!strcmp(args,"AUTO")) {
          setting.active=false;
          Serial.println("TYPEB_SET ant=A mode=AUTO");
        } else {
          int end=0;
          char extra=0;
          const int fields=sscanf(args,"%u %u %u %n",&newDrive,&newDac,&newAmCode,&end);
          const bool validTail=!args[end]||(ant==0&&sscanf(args+end,"%u %c",&finalDelay,&extra)==1&&finalDelay<=80);
          if(fields!=3||newDrive>15||newDac>255||newAmCode>15||!validTail) {
            Serial.println("TYPEB_ERROR syntax=TYPEB_optional_ant_drive_dac_am_code_optional_A_delay"); continue;
          }
          setting={uint8_t(newDrive),uint8_t(newDac),uint8_t(newAmCode),true,uint8_t(finalDelay)};
          Serial.printf("TYPEB_SET ant=%c drive=%u dac=%u write_am_code=%u",'A'+ant,setting.drive,setting.dac,setting.amCode);
          if(ant==0) Serial.printf(" final_delay_ms=%u",setting.finalDelayMs);
          Serial.println();
        }
        autoPresence.reset(ant); testPassed[ant]=testFailed[ant]=false;
        refreshLeds();
        continue;
      }
      const uint8_t resumeMask=antennaMask;
      off(); antennaMask=0; leds(false,false);
      if(!strncmp(line,"AUTO ",5)) {
        if(blockTest.active()||ndefTest.active()) { Serial.println("COMMAND_ERROR transaction_active"); continue; }
        autoCommand(line,resumeMask); continue;
      }
      if(line[0]=='N') {
        if(blockTest.active()) { Serial.println("COMMAND_ERROR block_transaction_active"); continue; }
        if(!strncmp(line,"NRANDOM ",8)) {
          char ant=0,tech=0;
          sscanf(line,"NRANDOM %c %c",&ant,&tech);
          if(runNdefTest(line,ant,tech)) recordTestResult(ant-'A',ndefTest.lastPassed());
          check(aat.verify(),"AAT values retained after NDEF write/read");
        } else ndefTest.command(line,drive);
      } else {
        if(ndefTest.active()) { Serial.println("COMMAND_ERROR ndef_transaction_active"); continue; }
        if(!strncmp(line,"READ ",5) || !strncmp(line,"RANDOM ",7) || !strncmp(line,"AAT",3) || !strncmp(line,"RFPROBE ",8)) {
          if(blockTest.active()) { Serial.println("COMMAND_ERROR block_transaction_active"); continue; }
          if(!strncmp(line,"READ ",5)) readCard(line);
          else if(!strncmp(line,"AAT",3)) aatCommand(line);
          else if(!strncmp(line,"RFPROBE ",8)) rfProbe(line);
          else randomClassicTest(line);
        } else blockTest.command(line,drive,drive);
      }
      continue;
    }
    if(ch=='@') { lineMode=true; overflow=false; used=0; continue; }
    if(ch=='i'||ch=='?') { help(); status(); continue; }
    if(blockTest.active()||ndefTest.active()) continue;
    if(ch=='t') { detailed=!detailed; Serial.printf("DETAIL=%u\n",detailed); continue; }
    if(ch=='a'||ch=='1'||ch=='2'||ch=='s') {
      off(); antennaMask=ch=='a'?3:ch=='1'?1:ch=='2'?2:0; leds(false,false);
      Serial.printf("SCAN mask=%u\n",antennaMask);
    } else if(ch=='n'||ch=='v'||ch=='b'||ch=='f') {
      off(); protocolMask=ch=='n'?1:ch=='v'?5:ch=='b'?7:15;
      Serial.printf("PROTOCOL mask=%u\n",protocolMask);
    } else if(ch=='d') {
      off(); drive=drive==DEFAULT_DRIVE?3:drive==3?HIGH_DRIVE_PRESET:DEFAULT_DRIVE;
      Serial.printf("DRIVE=%u\n",drive);
    }
  }
}
void setup() {
  Serial.begin(115200); delay(700);
  if(!statusLeds.begin()) fatal("LED initialize",ERR_IO);
  if(xTaskCreate(ledService,"write_read_led",3072,nullptr,1,&ledTaskHandle)!=pdPASS) fatal("LED task",ERR_IO);
  leds(false,false);
  Serial.println("\nST25R3916B Mini AAT / ESP32-S3 Mini / I2C / AAT boot self-test");
  Serial.printf("SDA=%d SCL=%d IRQ=%d address=0x%02X I2C_HZ=%lu\n",SDA_PIN,SCL_PIN,IRQ_PIN,I2C_ADDRESS,I2C_HZ);
  if(!Wire.begin(SDA_PIN,SCL_PIN,I2C_HZ)) fatal("Wire.begin",ERR_IO);
  Wire.setTimeOut(25);
  bool ack=false;
  for(int i=0;i<15;++i) { Wire.beginTransmission(I2C_ADDRESS); if(Wire.endTransmission()==0) { ack=true; break; } delay(100); }
  if(!ack) fatal("I2C_0x50_NACK",ERR_IO);
  check(nfc.rfalNfcInitialize(),"RFAL initialize"); ready=true; off();
  check(aat.begin(),"AAT output and initial DAC readback");
  uint8_t identity=0; check(reader.st25r3916ReadRegister(ST25R3916_REG_IC_IDENTITY,&identity),"chip identity");
  Serial.printf("IC_IDENTITY=0x%02X\n",identity);
  for(uint8_t ant=0;ant<2;++ant) { check(cards.apply(profile(ant)),"path preflight"); Serial.printf("PATH ant=%c RFO%u verified\n",'A'+ant,ant?1:2); }
  blockTest.begin(); ndefTest.begin();
  const bool pending=blockTest.active()||ndefTest.active();
  if(pending) antennaMask=0;
  bool aatPassed=true;
  for(uint8_t ant=0;ant<2;++ant) {
    ReturnCode rc=aat.selfTest(ant,drive);
    if(rc==ERR_NONE&&AUTO_TUNE_ON_BOOT&&!pending) rc=aat.tune(ant,drive);
    if(rc!=ERR_NONE) {
      aatPassed=false;
      Serial.printf("AAT_WARNING ant=%c rc=%u; retained previous tuning\n",'A'+ant,rc);
    }
    check(aat.verify(),"AAT boot readback");
  }
  aatBootState=aatPassed?AatBootState::Pass:AatBootState::Fail;
  aatBlue=aatPassed;
  refreshLeds();
  if(aatPassed) delay(AAT_BOOT_LED_HOLD_MS);
  help(); Serial.println("READY AUTO_WRITE_READ continuous=1 repeat_min_ms=1000 + AAT; A=CN3/RFO2 ordinary LED, B=CN2/RFO1 RGB green");
  status();
}
void loop() {
  handleSerial();
  refreshLeds();
  if(antennaMask && !blockTest.active() && !ndefTest.active()) {
    for(uint8_t ant=0;ant<2;++ant) {
      if(antennaMask&(1<<ant)) scan(ant);
      handleSerial();
    }
    ++rounds;
  } else delay(5);
  if(detailed && millis()-lastStatus>=3000) { lastStatus=millis(); status(); }
}
