#pragma once
#include <stdint.h>

constexpr uint8_t LED_AAT_READY=1<<2;
constexpr uint8_t LED_AAT_FAULT=1<<5;
// One task owns the RMT output so flashing continues during RF operations.
struct LedFeedbackFrame { bool a,b,blue; };
inline LedFeedbackFrame ledFeedbackFrame(uint8_t request,uint32_t now) {
  const bool flash=(now/180)%2==0;
  const bool aatFault=request&LED_AAT_FAULT;
  const bool aatReady=request&LED_AAT_READY;
  return {bool((request&8)?flash:request&1),bool(!aatFault&&!aatReady&&((request&16)?flash:request&2)),
    aatFault?flash:aatReady};
}
