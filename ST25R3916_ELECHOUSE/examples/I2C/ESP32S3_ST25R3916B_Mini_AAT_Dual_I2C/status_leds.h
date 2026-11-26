#pragma once
#include <Arduino.h>
#include <esp32-hal-rmt.h>
#include "board_config.h"

// Reuses the project's validated S3 SuperMini GPIO48 LED waveform:
// WS2812 GRB packet + trailing DC level for the separate discrete LED.
class S3StatusLeds {
 public:
  bool begin() {
    ready_ = rmtInit(BoardConfig::LED_PIN, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, 10000000);
    return ready_ && set(false, false);
  }
  // a: antenna-A ordinary LED; b: antenna-B RGB green; blue: AAT completed.
  bool set(bool a, bool b, bool blue=false) {
    const int mask=(a?1:0)|((b&&!blue)?2:0)|(blue?4:0);
    if(!ready_) return false;
    if(mask==lastMask_) return true;
    frame_[0]={}; frame_[0].duration0=1600; frame_[0].duration1=1600;
    const uint8_t grb[3]={static_cast<uint8_t>((b&&!blue)?BoardConfig::STATUS_RGB_BRIGHTNESS:0),0,
      static_cast<uint8_t>(blue?BoardConfig::STATUS_RGB_BRIGHTNESS:0)};
    size_t pos=1;
    for(uint8_t value:grb) for(int bit=7;bit>=0;--bit) {
      const bool one=(value&(1U<<bit))!=0;
      frame_[pos]={}; frame_[pos].level0=1;
      frame_[pos].duration0=one?8:4; frame_[pos].duration1=one?4:8; ++pos;
    }
    frame_[25]=frame_[0];
    const uint8_t idle=a==BoardConfig::DISCRETE_LED_ACTIVE_HIGH?HIGH:LOW;
    if(!rmtSetEOT(BoardConfig::LED_PIN,idle)||!rmtWrite(BoardConfig::LED_PIN,frame_,26,100)) return false;
    lastMask_=mask; return true;
  }
 private:
  bool ready_=false;
  int lastMask_=-1;
  rmt_data_t frame_[26]={}; // Must outlive a possibly timed-out RMT transmission.
};
