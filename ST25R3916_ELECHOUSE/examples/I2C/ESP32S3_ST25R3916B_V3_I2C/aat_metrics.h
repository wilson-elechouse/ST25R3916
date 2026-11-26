#pragma once
#include <stdint.h>

// Diagnostic distance to configured raw targets, not antenna efficiency.
struct AatMetrics {
  int amplitudeError=0,phaseError=0;
  unsigned cost=0,worstCost=0,targetFitBasisPoints=0,phaseMargin=0,dacMargin=0;
  static unsigned magnitude(int v) { return unsigned(v<0?-v:v); }
  static unsigned larger(unsigned a,unsigned b) { return a>b?a:b; }
  static AatMetrics calculate(uint8_t amp,uint8_t phase,uint8_t dac,uint8_t ampTarget,uint8_t phaseTarget) {
    AatMetrics m;
    m.amplitudeError=int(amp)-ampTarget; m.phaseError=int(phase)-phaseTarget;
    m.cost=magnitude(m.amplitudeError)+2*magnitude(m.phaseError);
    m.worstCost=larger(ampTarget,255-ampTarget)+2*larger(phaseTarget,255-phaseTarget);
    m.targetFitBasisPoints=((m.worstCost-m.cost)*10000U+m.worstCost/2)/m.worstCost;
    m.phaseMargin=phase<128?phase:255-phase; m.dacMargin=dac<128?dac:255-dac;
    return m;
  }
  // DS13541 rev11 section 4.4.11: valid only for unsaturated codes 1..254.
  static unsigned phaseCentiDegrees(uint8_t raw) {
    return 16300U-(unsigned(raw)*14600U+127U)/255U;
  }
};
