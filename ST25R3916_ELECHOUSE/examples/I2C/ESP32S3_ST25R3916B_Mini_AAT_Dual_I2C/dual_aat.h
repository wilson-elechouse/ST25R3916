#pragma once
#include <Arduino.h>
#include <rfal_product.h>
#include "board_config.h"
#include "aat_metrics.h"

class DualAat {
 public:
  DualAat(RfalRfST25R3916Class &rf,RfalProductReader &cards):rf_(rf),cards_(cards) {}
  ReturnCode verify() {
    uint8_t io=0,op=0,a=0,b=0;
    ReturnCode rc=rf_.st25r3916ReadRegister(ST25R3916_REG_IO_CONF2,&io);
    if(rc==ERR_NONE) rc=rf_.st25r3916ReadRegister(ST25R3916_REG_OP_CONTROL,&op);
    if(rc==ERR_NONE) rc=readValues(a,b);
    if(rc==ERR_NONE && (!(io&ST25R3916_REG_IO_CONF2_aat_en)||!(op&ST25R3916_REG_OP_CONTROL_en))) rc=ERR_HW_MISMATCH;
    if(rc==ERR_NONE && configured_ && (a!=valueA_||b!=valueB_)) rc=ERR_HW_MISMATCH;
    return rc;
  }
  ReturnCode begin() {
    ReturnCode rc=rf_.st25r3916SetRegisterBits(ST25R3916_REG_IO_CONF2,ST25R3916_REG_IO_CONF2_aat_en);
    if(rc==ERR_NONE) rc=readValues(valueA_,valueB_);
    if(rc==ERR_NONE) configured_=true;
    return rc==ERR_NONE?verify():rc;
  }
  bool completed() const { return executed_[0]&&executed_[1]; }
  uint8_t value(uint8_t antenna) const { return antenna?valueB_:valueA_; }
  // Temporary reader-only diagnostics. Caller restores the previous value
  // before returning to polling; the inactive DAC stays untouched.
  ReturnCode setForProbe(uint8_t antenna,uint8_t value) {
    if(antenna>1) return ERR_PARAM;
    ReturnCode rc=cards_.fieldOff();
    const uint8_t a=antenna?valueA_:value,b=antenna?value:valueB_;
    if(rc==ERR_NONE) rc=setValues(a,b);
    if(rc==ERR_NONE) { valueA_=a; valueB_=b; rc=verify(); }
    return rc;
  }
  ReturnCode measureForProbe(uint8_t antenna,uint8_t drive,uint8_t &amp,uint8_t &phase) {
    if(antenna>1) return ERR_PARAM;
    auto p=antenna?RfalAntennaProfile::dualB():RfalAntennaProfile::dualA();
    p.disableAat=false; p.driverResistance=drive;
    ReturnCode rc=cards_.start(p,false);
    unsigned sumA=0,sumP=0;
    if(rc==ERR_NONE) {
      delay(10);
      for(uint8_t i=0;i<8;++i) {
        uint8_t a=0,b=0; rc=measure(a,b); if(rc!=ERR_NONE) break;
        sumA+=a; sumP+=b; delay(2);
      }
    }
    const ReturnCode off=cards_.fieldOff(); if(off!=ERR_NONE) rc=off;
    if(rc==ERR_NONE) { amp=(sumA+4)/8; phase=(sumP+4)/8; rc=verify(); }
    return rc;
  }
  ReturnCode selfTest(uint8_t antenna,uint8_t drive) {
    if(antenna>1) return ERR_PARAM;
    bool responsive=false;
    ReturnCode rc=probeResponse(antenna,drive,responsive);
    if(rc==ERR_NONE&&!responsive&&drive<BoardConfig::AAT_SELF_TEST_WEAK_DRIVE)
      rc=probeResponse(antenna,BoardConfig::AAT_SELF_TEST_WEAK_DRIVE,responsive);
    if(rc==ERR_NONE&&!responsive) rc=ERR_HW_MISMATCH;
    Serial.printf("AAT_SELFTEST ant=%c status=%s rc=%u\n",'A'+antenna,rc==ERR_NONE?"PASS":"FAIL",rc);
    return rc;
  }
  ReturnCode tune(uint8_t antenna,uint8_t drive) {
    if(antenna>1) return ERR_PARAM;
    auto p=antenna?RfalAntennaProfile::dualB():RfalAntennaProfile::dualA();
    p.disableAat=false; p.driverResistance=drive;
    ReturnCode rc=cards_.start(p,false);
    if(rc!=ERR_NONE) return rc;
    delay(10);
    uint8_t oldA=0,oldB=0,oldAmp=0,oldPhase=0;
    rc=readValues(oldA,oldB);
    if(rc==ERR_NONE) rc=measure(oldAmp,oldPhase);
    if(rc!=ERR_NONE) { cards_.fieldOff(); return rc; }
    // V3: AAT_A controls only antenna A's C37; AAT_B controls B's C41.
    // Freeze the inactive DAC: this is not ST's two-capacitor single-antenna circuit.
    st25r3916AatTuneParams param={};
    param.aat_a_min=antenna?oldA:0; param.aat_a_max=antenna?oldA:255;
    param.aat_a_start=oldA; param.aat_a_stepWidth=antenna?0:32;
    param.aat_b_min=antenna?0:oldB; param.aat_b_max=antenna?255:oldB;
    param.aat_b_start=oldB; param.aat_b_stepWidth=antenna?32:0;
    param.phaTarget=BoardConfig::AAT_PHASE_TARGET; param.phaWeight=2;
    param.ampTarget=BoardConfig::AAT_AMPLITUDE_TARGET; param.ampWeight=1;
    param.doDynamicSteps=true; param.measureLimit=80;
    st25r3916AatTuneResult result={};
    Serial.printf("AAT_BEGIN ant=%c dac_A=%02X dac_B=%02X amp=%u phase=%u target_amp=%u target_phase=%u\n",
      'A'+antenna,oldA,oldB,oldAmp,oldPhase,param.ampTarget,param.phaTarget);
    rc=rf_.st25r3916AatTune(&param,&result);
    uint8_t amp=0,phase=0;
    if(rc==ERR_NONE) rc=setValues(result.aat_a,result.aat_b); // Apply best point, not last search trial.
    if(rc==ERR_NONE) { delay(10); rc=measure(amp,phase); }
    const bool kept=rc==ERR_NONE && score(amp,phase)<=score(oldAmp,oldPhase);
    if(kept) { valueA_=result.aat_a; valueB_=result.aat_b; }
    else {
      valueA_=oldA; valueB_=oldB;
      const ReturnCode resetRc=setValues(oldA,oldB);
      if(resetRc!=ERR_NONE) rc=resetRc;
    }
    const ReturnCode off=cards_.fieldOff();
    if(off!=ERR_NONE) rc=off;
    if(rc==ERR_NONE) rc=verify();
    executed_[antenna]=rc==ERR_NONE;
    Serial.printf("AAT_RESULT ant=%c rc=%u executed=%u applied=%u dac_A=%02X dac_B=%02X amp=%u phase=%u score_before=%u score_candidate=%u measures=%u\n",
      'A'+antenna,rc,executed_[antenna],kept,valueA_,valueB_,amp,phase,
      score(oldAmp,oldPhase),score(amp,phase),result.measureCnt);
    if(rc==ERR_NONE) {
      const uint8_t finalAmp=kept?amp:oldAmp,finalPhase=kept?phase:oldPhase;
      record(antenna,finalAmp,finalPhase,1,finalAmp,finalAmp,finalPhase,finalPhase,
        score(oldAmp,oldPhase),"UNKNOWN","LAST_TUNE");
      printEvaluation(antenna);
    }
    return rc;
  }
  ReturnCode evaluate(uint8_t antenna,uint8_t drive,const char *load) {
    if(antenna>1) return ERR_PARAM;
    const char *condition=!strcmp(load,"EMPTY")?"EMPTY":!strcmp(load,"LOADED")?"LOADED":"UNKNOWN";
    auto p=antenna?RfalAntennaProfile::dualB():RfalAntennaProfile::dualA();
    p.disableAat=false; p.driverResistance=drive;
    ReturnCode rc=cards_.start(p,false);
    if(rc!=ERR_NONE) return rc;
    delay(10);
    unsigned ampSum=0,phaseSum=0; uint8_t ampMin=255,ampMax=0,phaseMin=255,phaseMax=0;
    constexpr uint8_t samples=8;
    for(uint8_t i=0;i<samples;++i) {
      uint8_t amp=0,phase=0;
      rc=measure(amp,phase); if(rc!=ERR_NONE) break;
      ampSum+=amp; phaseSum+=phase;
      if(amp<ampMin) ampMin=amp; if(amp>ampMax) ampMax=amp;
      if(phase<phaseMin) phaseMin=phase; if(phase>phaseMax) phaseMax=phase;
      delay(2);
    }
    const ReturnCode off=cards_.fieldOff(); if(off!=ERR_NONE) rc=off;
    if(rc==ERR_NONE) rc=verify();
    if(rc!=ERR_NONE) { Serial.printf("AAT_EVAL_ERROR ant=%c rc=%u\n",'A'+antenna,rc); return rc; }
    const uint8_t amp=(ampSum+samples/2)/samples,phase=(phaseSum+samples/2)/samples;
    // A standalone measurement has no previous tuning point to compare against.
    record(antenna,amp,phase,samples,ampMin,ampMax,phaseMin,phaseMax,score(amp,phase),condition,"MEASURE");
    printEvaluation(antenna); return ERR_NONE;
  }
  void status() {
    uint8_t io=0,op=0,a=0,b=0;
    ReturnCode rc=rf_.st25r3916ReadRegister(ST25R3916_REG_IO_CONF2,&io);
    if(rc==ERR_NONE) rc=rf_.st25r3916ReadRegister(ST25R3916_REG_OP_CONTROL,&op);
    if(rc==ERR_NONE) rc=readValues(a,b);
    Serial.printf("AAT_STATUS rc=%u output_enabled=%u en=%u auto_boot=%u executed_A=%u executed_B=%u dac_A=%02X dac_B=%02X expected_A=%02X expected_B=%02X\n",
      rc,!!(io&ST25R3916_REG_IO_CONF2_aat_en),!!(op&ST25R3916_REG_OP_CONTROL_en),
      BoardConfig::AUTO_TUNE_ON_BOOT,executed_[0],executed_[1],a,b,valueA_,valueB_);
    for(uint8_t antenna=0;antenna<2;++antenna) if(evaluation_[antenna].available) printEvaluation(antenna);
  }
 private:
  ReturnCode probeResponse(uint8_t antenna,uint8_t drive,bool &responsive) {
    const uint8_t original=value(antenna);
    const uint8_t testDac[]={0,128,255};
    uint8_t ampMin=255,ampMax=0,phaseMin=255,phaseMax=0,points=0;
    ReturnCode rc=ERR_NONE;
    for(uint8_t dac:testDac) {
      uint8_t amp=0,phase=0;
      rc=setForProbe(antenna,dac);
      if(rc==ERR_NONE) rc=measureForProbe(antenna,drive,amp,phase);
      if(rc!=ERR_NONE) break;
      if(amp<ampMin) ampMin=amp;
      if(amp>ampMax) ampMax=amp;
      if(phase<phaseMin) phaseMin=phase;
      if(phase>phaseMax) phaseMax=phase;
      ++points;
    }
    const ReturnCode restore=setForProbe(antenna,original);
    if(restore!=ERR_NONE) rc=restore;
    const unsigned ampSpan=points?ampMax-ampMin:0;
    const unsigned phaseSpan=points?phaseMax-phaseMin:0;
    responsive=rc==ERR_NONE&&(ampSpan>=BoardConfig::AAT_SELF_TEST_MIN_CHANGE||
      phaseSpan>=BoardConfig::AAT_SELF_TEST_MIN_CHANGE);
    Serial.printf("AAT_RESPONSE ant=%c drive=%u points=%u amp_span=%u phase_span=%u response=%u rc=%u restored=%u\n",
      'A'+antenna,drive,points,ampSpan,phaseSpan,responsive,rc,restore==ERR_NONE);
    return rc;
  }
  struct Evaluation {
    bool available=false;
    uint8_t amp=0,phase=0,n=0,ampMin=0,ampMax=0,phaseMin=0,phaseMax=0;
    unsigned beforeCost=0;
    const char *load="UNKNOWN",*source="LAST_TUNE";
  } evaluation_[2];
  void record(uint8_t antenna,uint8_t amp,uint8_t phase,uint8_t n,uint8_t ampMin,uint8_t ampMax,
              uint8_t phaseMin,uint8_t phaseMax,unsigned beforeCost,const char *load,const char *source) {
    auto &e=evaluation_[antenna]; e.available=true; e.amp=amp; e.phase=phase; e.n=n;
    e.ampMin=ampMin; e.ampMax=ampMax; e.phaseMin=phaseMin; e.phaseMax=phaseMax;
    e.beforeCost=beforeCost; e.load=load; e.source=source;
  }
  void printEvaluation(uint8_t antenna) {
    const auto &e=evaluation_[antenna];
    const uint8_t dac=antenna?valueB_:valueA_;
    const auto m=AatMetrics::calculate(e.amp,e.phase,dac,BoardConfig::AAT_AMPLITUDE_TARGET,BoardConfig::AAT_PHASE_TARGET);
    const unsigned phaseMargin=e.phaseMin<unsigned(255-e.phaseMax)?e.phaseMin:255-e.phaseMax;
    const bool phaseNear=phaseMargin<=BoardConfig::AAT_EDGE_MARGIN_COUNTS;
    const bool dacNear=m.dacMargin<=BoardConfig::AAT_EDGE_MARGIN_COUNTS;
    const bool clipped=e.phaseMin==0||e.phaseMax==255;
    const char *verdict=phaseNear?"MEAS_LIMIT":dacNear?"DAC_LIMIT":m.cost==0?"TARGET_EXACT":"TARGET_OFFSET";
    Serial.printf("AAT_EVAL ant=%c source=%s load=%s samples=%u amp_raw=%u amp_target=%u amp_error=%+d phase_raw=%u phase_target=%u phase_error_raw=%+d ",
      'A'+antenna,e.source,e.load,e.n,e.amp,BoardConfig::AAT_AMPLITUDE_TARGET,m.amplitudeError,
      e.phase,BoardConfig::AAT_PHASE_TARGET,m.phaseError);
    if(e.phase==0) Serial.print("phase_deg=163..180_SAT ");
    else if(e.phase==255) Serial.print("phase_deg=0..17_SAT ");
    else if(clipped) Serial.print("phase_deg=UNRELIABLE ");
    else { unsigned deg=AatMetrics::phaseCentiDegrees(e.phase); Serial.printf("phase_deg=%u.%02u ",deg/100,deg%100); }
    Serial.printf("amp_min=%u amp_max=%u phase_min=%u phase_max=%u phase_margin_raw=%u dac=%u dac_margin=%u cost=%u ideal_cost=0 target_fit_pct=%u.%02u ",
      e.ampMin,e.ampMax,e.phaseMin,e.phaseMax,phaseMargin,dac,m.dacMargin,m.cost,
      m.targetFitBasisPoints/100,m.targetFitBasisPoints%100);
    if(!strcmp(e.source,"LAST_TUNE") && e.beforeCost) {
      const int improvement=(int(e.beforeCost)-int(m.cost))*10000/int(e.beforeCost);
      const unsigned absolute=unsigned(improvement<0?-improvement:improvement);
      Serial.printf("improvement_pct=%s%u.%02u ",improvement<0?"-":"",absolute/100,absolute%100);
    } else Serial.print("improvement_pct=NA ");
    Serial.printf("phase_near_limit=%u dac_near_limit=%u verdict=%s rf_match=UNCALIBRATED\n",phaseNear,dacNear,verdict);
  }
  static unsigned score(uint8_t amp,uint8_t phase) {
    return abs(int(amp)-BoardConfig::AAT_AMPLITUDE_TARGET)+2*abs(int(phase)-BoardConfig::AAT_PHASE_TARGET);
  }
  ReturnCode readValues(uint8_t &a,uint8_t &b) {
    ReturnCode rc=rf_.st25r3916ReadRegister(ST25R3916_REG_ANT_TUNE_A,&a);
    return rc==ERR_NONE?rf_.st25r3916ReadRegister(ST25R3916_REG_ANT_TUNE_B,&b):rc;
  }
  ReturnCode setValues(uint8_t a,uint8_t b) {
    ReturnCode rc=rf_.st25r3916WriteRegister(ST25R3916_REG_ANT_TUNE_A,a);
    return rc==ERR_NONE?rf_.st25r3916WriteRegister(ST25R3916_REG_ANT_TUNE_B,b):rc;
  }
  ReturnCode measure(uint8_t &amp,uint8_t &phase) {
    ReturnCode rc=rf_.rfalChipMeasureAmplitude(&amp);
    return rc==ERR_NONE?rf_.st25r3916MeasurePhase(&phase):rc;
  }
  RfalRfST25R3916Class &rf_;
  RfalProductReader &cards_;
  uint8_t valueA_=0x80,valueB_=0x40;
  bool configured_=false,executed_[2]={};
};
