#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// Continuous automatic attempts with a minimum interval per card/antenna.
// Type B shares a timer per antenna to tolerate changing PUPIs across RF resets.
class AutoPresence {
 public:
  enum class Result : uint8_t { Pending, Pass, Fail, Unsupported };
  struct Entry {
    bool used=false,seen=false,attempted=false;
    char tech=0; uint8_t length=0,uid[10]={};
    uint16_t misses=0; uint32_t lastSeen=0,lastAttempt=0;
    Result result=Result::Pending;
  };
  struct Summary { bool present=false,pass=false,fail=false; };
  static constexpr uint32_t REMOVAL_MS=3000;
  static constexpr uint32_t TEST_INTERVAL_MS=1000;
  static constexpr uint16_t REMOVAL_SCANS=3;
  static constexpr size_t CAPACITY=32;
  void beginScan(uint8_t ant) {
    if(ant>1) return;
    for(auto &e:entries_[ant]) e.seen=false;
  }
  Entry *observe(uint8_t ant,char tech,const uint8_t *uid,uint8_t length,uint32_t now) {
    if(ant>1||!uid||!length||length>10) return nullptr;
    Entry *free=nullptr;
    for(auto &e:entries_[ant]) {
      if(!e.used) { if(!free) free=&e; continue; }
      if(e.tech==tech&&(tech=='B'||(e.length==length&&!memcmp(e.uid,uid,length)))) {
        e.seen=true; e.misses=0; e.lastSeen=now; return &e;
      }
    }
    if(!free) return nullptr; // Never evict an active card and lose its timer.
    *free={}; free->used=free->seen=true; free->tech=tech;
    free->length=length; memcpy(free->uid,uid,length); free->lastSeen=now; return free;
  }
  bool startAttempt(Entry &e,uint32_t now) {
    if(e.attempted&&(e.result==Result::Unsupported||uint32_t(now-e.lastAttempt)<TEST_INTERVAL_MS)) return false;
    e.attempted=true; e.lastAttempt=now; return true;
  }
  void finish(Entry &e,Result result) { e.result=result; }
  void endScan(uint8_t ant,uint32_t now) {
    if(ant>1) return;
    for(auto &e:entries_[ant]) if(e.used&&!e.seen) {
      if(e.misses<65535) ++e.misses;
      if(e.misses>=REMOVAL_SCANS&&uint32_t(now-e.lastSeen)>=REMOVAL_MS) e={};
    }
  }
  Summary summary(uint8_t ant) const {
    Summary s={}; if(ant>1) return s;
    for(const auto &e:entries_[ant]) if(e.used&&e.seen) {
      s.present=true;
      s.pass|=e.result==Result::Pass;
      s.fail|=e.result==Result::Fail||e.result==Result::Unsupported;
    }
    return s;
  }
  void reset(uint8_t ant) { if(ant<2) for(auto &e:entries_[ant]) e={}; }
 private:
  Entry entries_[2][CAPACITY]={};
};
