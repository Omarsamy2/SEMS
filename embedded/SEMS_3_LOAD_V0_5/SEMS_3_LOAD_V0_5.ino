#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <math.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>
#include <esp_system.h>
#include "priority_policy.h"
#if __has_include("secrets.h")
#include "secrets.h"
#else
const char* WIFI_SSID = "";
const char* WIFI_PASSWORD = "";
#endif

// SEMS v0.13: confirmed GPIO4/5/6 wiring. Low-voltage DC prototype only.
#ifndef SEMS_CONTROL_TOKEN
#define SEMS_CONTROL_TOKEN ""
#endif
#ifndef SEMS_AP_PASSWORD
#define SEMS_AP_PASSWORD ""
#endif
// Active-high logic-level MOSFET gates; external pulldowns required.
constexpr int SDA_PIN=8,SCL_PIN=9;
constexpr uint32_t SAMPLE_MS=100, OVERLOAD_MS=3000, OFF_MS=3000, SCHEDULE_SWITCH_MS=300;
constexpr float HARD_MAX_A=5.0f; // maximum configured channel rating
constexpr float BENCH_MAX_A=0.25f; // independent provisional prototype software trip; not a fuse
float budget=0.70f, rate=0.15f;
bool stream=false, apMode=false;
uint32_t reportAt=0;
constexpr uint32_t REPORT_MS=1000, DISCONNECT_MS=3000, TEST_MS=5000;
bool automatic=false, allOnline=false, over=false, serverStarted=false;
uint32_t overSince=0, sampleAt=0, wifiAt=0, events=0;
uint32_t lastBudgetSwitch=0;
const char* budgetState="manual";
int nextShedChannel=0;
uint32_t overloadRemaining=0;
float total=0;
// 5 V bench supply must be measurable upstream of the switches even when OFF.
constexpr float SUPPLY_MIN_V=4.0f, SUPPLY_MAX_V=5.5f;
constexpr uint32_t SUPPLY_STABLE_MS=3000, MAX_SAMPLE_GAP_MS=1000;
bool supplyReady=false,supplyQualifying=false, recoveryPending=false;
uint32_t supplyGoodSince=0,powerInterruptions=0;
const char* supplyState="checking";
const char* restartReason="startup";
WebServer server(80);
Preferences prefs;
constexpr const char* LOCAL_TZ="EST5EDT,M3.2.0/2,M11.1.0/2";
bool storageReady=false,storageFault=false,ntpStarted=false;
struct DailyWindow { bool enabled=false; int start=480,end=1080; };
DailyWindow windows[3],rankWindow;
int baseRanks[3]={1,2,3},timedRanks[3]={1,2,3};
int localMinute(){time_t t=time(nullptr);if(t<1704067200)return -1;struct tm v;localtime_r(&t,&v);return v.tm_hour*60+v.tm_min;}
bool scheduleAllows(int i,int minute){return schedulePermitsOutput(windows[i].enabled,minute,windows[i].start,windows[i].end);}
void persistState();
struct Channel {
  uint8_t address,pin,priority;
  const char* name;
  bool enabled=false, online=false, locked=false, shed=false, wanted=false, previousValid=false;
  bool manualRestart=true;
  const char* fault="";
  float voltage=0,current=0,power=0,previousPower=0,peak=0;
  float limit=HARD_MAX_A, expected=0, wattLimit=0, voltageMin=0, voltageMax=0;
  float faultCurrent=0,faultVoltage=0,faultPower=0;
  bool faultMeasured=false, configTrip=false, correctionAuthorized=false;
  float persistedEstimate=0;
  double wh=0;
  uint32_t changed=0, lowSince=0, testUntil=0;
  bool lowActive=false, disconnected=false, testing=false;
  float lastOnPower=0;
  bool profileAuto=true, profileValid=false;
  const char* profile="unverified";
  uint8_t profileSamples=0;
  uint32_t profileAt=0;
  float profileSumV=0,profileSumI=0,profileSumP=0,profileMinP=0,profileMaxP=0;
  float learnedV=0,learnedI=0,learnedP=0;
};
Channel channels[]={
  {0x40,4,1,"Cooling Fan"},
  {0x41,5,2,"LED 1"},
  {0x44,6,3,"LED 2"}
};
// Persist logical requests, limits, schedules and fault latches, never GPIO state.
struct SavedChannel {
  float limit,expected,wattLimit,voltageMin,voltageMax,estimate,faultCurrent,faultVoltage,faultPower;
  uint8_t wanted,locked,profileAuto,faultCode,configTrip,authorized,measured;
};
struct SavedState {
  uint32_t magic;
  float budget,rate;
  uint8_t automatic,base[3],timed[3],windowEnabled[4];
  uint16_t start[4],end[4];
  SavedChannel c[3];
};
SavedState lastSaved{};
const char* faultLabels[]={"","overcurrent","bench_overcurrent","sensor_offline","power_limit","unknown_fault"};
uint8_t faultCode(const char* fault){for(uint8_t i=0;i<5;i++)if(strcmp(fault,faultLabels[i])==0)return i;return 5;}
void persistState(){
  if(!storageReady||storageFault)return;
  SavedState v;memset(&v,0,sizeof(v));v.magic=0x53454d34;v.budget=budget;v.rate=rate;v.automatic=automatic;
  for(int i=0;i<4;i++){DailyWindow &w=i==3?rankWindow:windows[i];v.windowEnabled[i]=w.enabled;v.start[i]=w.start;v.end[i]=w.end;}
  for(int i=0;i<3;i++){
    Channel &c=channels[i];v.base[i]=baseRanks[i];v.timed[i]=timedRanks[i];
    auto &p=v.c[i];p.limit=c.limit;p.expected=c.profileAuto?0:c.expected;p.wattLimit=c.wattLimit;p.voltageMin=c.voltageMin;p.voltageMax=c.voltageMax;p.estimate=c.persistedEstimate;
    p.wanted=c.wanted;p.locked=c.locked;p.profileAuto=c.profileAuto;p.faultCode=faultCode(c.fault);p.configTrip=c.configTrip;p.authorized=c.correctionAuthorized;p.measured=c.faultMeasured;
    p.faultCurrent=c.faultCurrent;p.faultVoltage=c.faultVoltage;p.faultPower=c.faultPower;
  }
  if(memcmp(&v,&lastSaved,sizeof(v))!=0){
    if(prefs.putBytes("state", &v,sizeof(v))!=sizeof(v)){storageFault=true;automatic=false;for(auto &c:channels){digitalWrite(c.pin,LOW);c.enabled=false;c.wanted=false;c.shed=false;c.manualRestart=true;}Serial.println("NVS write failed; automatic restart inhibited");}
    else memcpy(&lastSaved,&v,sizeof(v));
  }
}
void restoreState(){
  storageReady=prefs.begin("sems-v4",false);if(!storageReady){storageFault=true;return;}
  SavedState v{};
  if(prefs.getBytesLength("state")!=sizeof(v)||prefs.getBytes("state",&v,sizeof(v))!=sizeof(v)||v.magic!=0x53454d34)return;
  if(!isfinite(v.budget)||v.budget<.1f||v.budget>10||!isfinite(v.rate)||v.rate<0||v.rate>10||!validRanks(v.base[0],v.base[1],v.base[2])||!validRanks(v.timed[0],v.timed[1],v.timed[2]))return;
  for(int i=0;i<4;i++)if(v.start[i]>1439||v.end[i]>1439||v.start[i]==v.end[i]||v.windowEnabled[i]>1)return;
  for(auto &p:v.c)if(!isfinite(p.limit)||p.limit<.01f||p.limit>HARD_MAX_A||!isfinite(p.estimate)||p.estimate<0||p.estimate>10||!isfinite(p.expected)||p.expected<0||p.expected>10||!isfinite(p.wattLimit)||p.wattLimit<0||p.wattLimit>2||p.faultCode>5)return;
  memcpy(&lastSaved,&v,sizeof(v));budget=v.budget;rate=v.rate;
  auto reset=esp_reset_reason();
  automatic=v.automatic&&(reset==ESP_RST_POWERON||reset==ESP_RST_BROWNOUT);
  recoveryPending=automatic;restartReason=automatic?"power_on_recovery":"startup";
  for(int i=0;i<4;i++){DailyWindow &w=i==3?rankWindow:windows[i];w.enabled=v.windowEnabled[i];w.start=v.start[i];w.end=v.end[i];}
  for(int i=0;i<3;i++){
    Channel &c=channels[i];auto &p=v.c[i];baseRanks[i]=v.base[i];timedRanks[i]=v.timed[i];c.priority=baseRanks[i];
    c.limit=p.limit;c.expected=p.expected;c.wattLimit=p.wattLimit;c.voltageMin=p.voltageMin;c.voltageMax=p.voltageMax;c.persistedEstimate=p.estimate;c.lastOnPower=p.estimate;c.locked=p.locked;c.profileAuto=p.profileAuto;
    c.fault=faultLabels[p.faultCode];c.faultMeasured=p.measured;c.faultCurrent=p.faultCurrent;c.faultVoltage=p.faultVoltage;c.faultPower=p.faultPower;
    c.wanted=automatic&&p.wanted;c.configTrip=c.wanted&&p.configTrip&&(p.faultCode==1||p.faultCode==4);c.correctionAuthorized=c.configTrip&&p.authorized;
    c.shed=c.wanted&&!c.fault[0];c.manualRestart=!c.wanted;
  }
  persistState();
}
bool reg(uint8_t addr,uint8_t r,uint16_t &out){
  Wire.beginTransmission(addr);Wire.write(r);
  if(Wire.endTransmission(false)!=0||Wire.requestFrom(addr,(uint8_t)2)!=2)return false;
  out=(uint16_t(Wire.read())<<8)|uint16_t(Wire.read());return true;
}
bool readChannel(Channel &c){
  uint16_t m,d,i,v,p;
  if(!reg(c.address,0xFE,m)||m!=0x5449||!reg(c.address,0xFF,d)||(d&0xFFF0)!=0x2270||
     !reg(c.address,0x01,i)||!reg(c.address,0x02,v)||!reg(c.address,0x03,p))return false;
  c.current=(int16_t)i*0.00125f;c.voltage=v*0.00125f;c.power=p*0.01f;return isfinite(c.power)&&isfinite(c.current)&&isfinite(c.voltage);
}
// Passive profiling only: no output switching or protection changes.
void resetProfileWindow(Channel &c){
  c.profileSamples=0;c.profileAt=0;c.profileSumV=0;c.profileSumI=0;c.profileSumP=0;
  c.profileMinP=0;c.profileMaxP=0;
}
void invalidateProfile(Channel &c){
  resetProfileWindow(c);c.profileValid=false;c.profile="unverified";
  c.learnedV=0;c.learnedI=0;c.learnedP=0;
  if(c.profileAuto){c.expected=0;if(!c.wanted)c.lastOnPower=0;}
}
void learnProfile(Channel &c,uint32_t now){
  if(!c.profileAuto||!c.enabled||!c.online||c.fault[0])return;
  if(now-c.changed<2000)return;
  if(c.profileAt&&now-c.profileAt<500)return;
  if(c.profileAt&&now-c.profileAt>1500)resetProfileWindow(c);
  // Reject absent supply, reverse current, near-zero and unsafe readings.
  // Do not infer identity or learn a budget from abnormal measurements.
  if(c.voltage<4.0f||c.voltage>5.5f||c.current<0.005f||
     c.current>fminf(c.limit,BENCH_MAX_A)||c.power<0.02f||
     (c.wattLimit>0&&c.power>c.wattLimit)){
    invalidateProfile(c);return;
  }
  c.profileAt=now;
  if(c.profileSamples==0)c.profileMinP=c.profileMaxP=c.power;
  c.profileMinP=fminf(c.profileMinP,c.power);c.profileMaxP=fmaxf(c.profileMaxP,c.power);
  c.profileSumV+=c.voltage;c.profileSumI+=c.current;c.profileSumP+=c.power;
  if(++c.profileSamples<6)return;
  float v=c.profileSumV/6.0f,i=c.profileSumI/6.0f,p=c.profileSumP/6.0f;
  bool stable=c.profileMaxP-c.profileMinP<=fmaxf(0.03f,p*0.20f);
  if(stable){
    // Learn electrical consumption only; no device identity inference.
    bool changed=!c.profileValid||fabsf(c.learnedP-p)>fmaxf(.03f,c.learnedP*.20f);
    c.profileValid=true;c.profile="measured";c.learnedV=v;c.learnedI=i;c.learnedP=p;
    c.expected=p*1.05f;
    if(c.persistedEstimate<=0||fabsf(c.persistedEstimate-p)>fmaxf(.03f,c.persistedEstimate*.20f)){c.persistedEstimate=p;persistState();}
    if(changed)Serial.printf("PROFILE %s: auto matching complete, %.3f V %.4f A %.3f W; expected %.3f W\n",c.name,v,i,p,c.expected);
  }else{invalidateProfile(c);}
  resetProfileWindow(c);
}
// Every energizing path (manual, scheduled, test, recovery) passes this gate.
void output(Channel &c,bool on){
  const int i=int(&c-channels);
  if(on&&(!scheduleAllows(i,localMinute())||storageFault))on=false;
  // Always drive LOW when commanded off, even if the cached state was already OFF.
  if(!on)digitalWrite(c.pin,LOW);
  if(c.enabled!=on){if(on)digitalWrite(c.pin,HIGH);c.enabled=on;c.changed=millis();c.lowActive=false;c.disconnected=false;resetProfileWindow(c);if(!on)c.testing=false;}
}
bool enforceScheduleOff(){
  const int minute=localMinute();
  bool changed=false;
  for(int i=0;i<3;i++){
    Channel &c=channels[i];
    if(!scheduleAllows(i,minute)){
      const bool wasOn=c.enabled;
      output(c,false);c.shed=c.wanted&&!c.fault[0];
      if(wasOn){changed=true;lastBudgetSwitch=millis();Serial.printf("SCHEDULE OFF %s: local minute %d, end %d\n",c.name,minute,windows[i].end);}
    }
  }
  return changed;
}
void trip(Channel &c,const char* reason){
  const bool configurable=strcmp(reason,"overcurrent")==0||strcmp(reason,"power_limit")==0;
  // A hard fault supersedes a previously recoverable configuration trip.
  if(c.fault[0]==0||(!configurable&&c.configTrip)){
    c.configTrip=configurable&&c.enabled&&c.wanted&&c.online&&fabsf(c.current)<=BENCH_MAX_A;
    c.correctionAuthorized=false;
    c.fault=reason;c.faultMeasured=c.online;
    c.faultCurrent=c.current;c.faultVoltage=c.voltage;c.faultPower=c.power;
    Serial.printf("FAULT %s: %s, V=%.3f I=%.4f P=%.3f\n",c.name,reason,c.voltage,c.current,c.power);
  }
  output(c,false);
  // Remember the request even for a hard fault, but keep it latched until inspected.
  if(!c.wanted)c.correctionAuthorized=false;
  c.shed=false;
  // Preserve the pre-trip estimate for budget admission after a corrected setting.
  resetProfileWindow(c);persistState();
}
void stopAll(){
  automatic=false;over=false;recoveryPending=false;
  for(auto &c:channels){output(c,false);c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;}
  for(auto &w:windows)w.enabled=false;
  persistState();
}
// Only a voltage excursion in AUTO is recoverable. Sensor loss, sampling gaps,
 // explicit STOP, and latched electrical faults require deliberate rearm.
void inhibitForSupply(const char* reason){
  bool recoverable=(strcmp(reason,"supply_out_of_range")==0||strcmp(reason,"sensor_unavailable")==0)&&(automatic||recoveryPending);
  if(supplyReady||(!recoveryPending&&recoverable)){
    powerInterruptions++;restartReason=reason;
    Serial.printf("POWER INTERLOCK: %s; all loads OFF; %s\n",reason,recoverable?"automatic recovery pending":"manual restart required");
  }
  supplyReady=false;supplyQualifying=false;over=false;
  if(recoverable){
    recoveryPending=true;
    for(auto &c:channels){
      output(c,false);
      c.shed=c.wanted&&!c.fault[0];
      if(c.shed)c.manualRestart=false;
    }
  }else{
    restartReason=reason;stopAll();
    for(auto &c:channels){c.manualRestart=true;invalidateProfile(c);}
  }
}
void sample(){
  uint32_t now=millis(),dt=now-sampleAt;
  bool integrate=sampleAt!=0&&dt<=2000;
  bool staleGap=sampleAt!=0&&dt>MAX_SAMPLE_GAP_MS;
  sampleAt=now;allOnline=true;total=0;
  bool busGood=true;
  if(staleGap)inhibitForSupply("sampling_gap");
  for(auto &c:channels){
    c.online=readChannel(c);
    if(!c.online){allOnline=false;busGood=false;c.previousValid=false;inhibitForSupply("sensor_unavailable");continue;}
    if(c.voltage<SUPPLY_MIN_V||c.voltage>SUPPLY_MAX_V){busGood=false;inhibitForSupply("supply_out_of_range");}
    if(integrate&&c.previousValid)c.wh+=(c.previousPower+c.power)*0.5*dt/3600000.0;
    c.previousPower=c.power;c.previousValid=true;c.peak=fmaxf(c.peak,c.power);total+=c.power;
    if(fabsf(c.current)>BENCH_MAX_A)trip(c,"bench_overcurrent");
    else if(fabsf(c.current)>c.limit)trip(c,"overcurrent");
    else if(c.wattLimit>0&&c.power>c.wattLimit)trip(c,"power_limit");
    // Only flag a suspected open load when rated/measured consumption warrants it.
    // Current below 5 mA for 3 s while commanded ON is an advisory, not proof.
    if(c.enabled&&fmaxf(c.expected,c.lastOnPower)>=0.05f&&fabsf(c.current)<0.005f){
      if(!c.lowActive){c.lowActive=true;c.lowSince=now;}
      if(now-c.lowSince>=DISCONNECT_MS)c.disconnected=true;
    }else{c.lowActive=false;c.disconnected=false;}
    if(c.enabled&&busGood&&c.power>0&&now-c.changed>=SAMPLE_MS)c.lastOnPower=c.power;
    learnProfile(c,now);
    if(c.testing&&(int32_t)(now-c.testUntil)>=0){output(c,false);c.wanted=false;c.shed=false;}
  }
  // Stop every output if aggregate consumption is unknown. Require deliberate rearm.
  if(!allOnline||!busGood){
    supplyState=!allOnline?"sensor_unavailable":"voltage_out_of_range";
    inhibitForSupply(!allOnline?"sensor_unavailable":"supply_out_of_range");
  }else{
    if(!supplyQualifying){supplyQualifying=true;supplyGoodSince=now;}
    if(now-supplyGoodSince>=SUPPLY_STABLE_MS){
      supplyReady=true;
      if(recoveryPending){recoveryPending=false;lastBudgetSwitch=now;Serial.println("SUPPLY STABLE: resuming requested loads in priority order");}
    }
    supplyState=supplyReady?"ready":"stabilizing";
  }
}
bool canEnable(Channel &c){
  return supplyReady&&allOnline&&c.online&&!c.fault[0]&&fabsf(c.current)<=fminf(c.limit,BENCH_MAX_A)&&(c.wattLimit==0||c.power<=c.wattLimit);
}
void shedForBudget(int i,uint32_t now){
  Channel &c=channels[i];output(c,false);c.shed=true;events++;
  lastBudgetSwitch=now;over=false;
  Serial.printf("BUDGET SHED %s: priority %u, total %.3f W, budget %.3f W\n",c.name,c.priority,total,budget);
}
// Entering AUTO explicitly re-arms saved, enabled schedules that were paused in MANUAL.
void armScheduledRequests(){
  for(int i=0;i<3;i++){
    Channel &c=channels[i];
    if(windows[i].enabled&&!c.fault[0]){c.wanted=true;c.manualRestart=false;c.shed=!c.enabled;}
  }
}
// Use an already measured load estimate, even if its schedule previously turned it off.
float restoreNeed(Channel &c){
  float known=fmaxf(c.expected,c.lastOnPower*1.05f);
  if(c.profileAuto)known=fmaxf(known,c.persistedEstimate*1.05f);
  return known>0?known:c.voltage*fminf(c.limit,BENCH_MAX_A);
}
void rearmCorrected(Channel &c);
void manage(){
  nextShedChannel=0;overloadRemaining=0;
  // OFF is unconditional and independent of AUTO, budget, lock, or recovery.
  const bool scheduleStopped=enforceScheduleOff();
  if(!allOnline||!supplyReady){over=false;budgetState="supply_interlock";return;}
  if(!automatic||storageFault){over=false;budgetState="manual";return;}
  uint32_t now=millis();
  const int minute=localMinute();
  const bool timed=rankWindow.enabled&&minute>=0&&inDailyWindow(minute,rankWindow.start,rankWindow.end);
  bool switchedOff=scheduleStopped;
  for(int i=0;i<3;i++){
    Channel &c=channels[i];c.priority=timed?timedRanks[i]:baseRanks[i];
    if(c.enabled&&rankWindow.enabled&&minute<0){
      output(c,false);c.shed=c.wanted;lastBudgetSwitch=now;switchedOff=true;
    }
    rearmCorrected(c);
    if(windows[i].enabled&&c.wanted&&!c.enabled&&!c.fault[0])c.shed=true;
  }
  if(switchedOff)return; // measure again before admitting another load
  if(rankWindow.enabled&&minute<0){budgetState="waiting_clock";return;}
  PriorityLoad plan[3];
  for(int i=0;i<3;i++){
    Channel &c=channels[i];
    float need=restoreNeed(c);
    bool pending=c.shed&&c.wanted&&!c.manualRestart&&canEnable(c)&&need>0&&scheduleAllows(i,minute);
    plan[i]={c.priority,c.enabled,c.locked,pending,c.power,need};
  }
  if(total>budget){
    int i=lowestRunning(plan,3);
    if(i<0){over=false;budgetState="no_unlocked_load";return;}
    budgetState="over_budget";nextShedChannel=i+1;
    if(!over){over=true;overSince=now;}
    uint32_t elapsed=now-overSince;
    if(elapsed<OVERLOAD_MS){overloadRemaining=OVERLOAD_MS-elapsed;return;}
    shedForBudget(i,now);budgetState="shedding";nextShedChannel=0;
    return;
  }
  over=false;budgetState="within_budget";
  // Select by priority BEFORE checking headroom or minimum OFF interval:
  // lower-ranked pending loads cannot leapfrog the highest eligible request.
  int i=highestPending(plan,3);
  if(i<0)return;
  budgetState="waiting_priority";
  // An impossible high-ranked request must not block all feasible lower loads.
  while(i>=0&&!canRestore(total,plan[i].restoreWatts,budget)&&replacementVictim(plan,3,i,total,budget)<0){
    plan[i].pending=false;i=highestPending(plan,3);
  }
  if(i<0){budgetState="waiting_capacity";return;}
  Channel &c=channels[i];
  // At a schedule boundary, allow a new measured sample between starts rather
  // than waiting out the overload timer. Keep the per-channel OFF cooldown.
  const uint32_t switchDelay=windows[i].enabled?SCHEDULE_SWITCH_MS:OVERLOAD_MS;
  if(now-c.changed<OFF_MS||now-lastBudgetSwitch<switchDelay)return;
  if(canRestore(total,plan[i].restoreWatts,budget)){
    output(c,true);c.shed=false;lastBudgetSwitch=now;budgetState="restoring";
    Serial.printf("%s %s: priority %u\n",windows[i].enabled?"SCHEDULE ON / RESTORE":"BUDGET RESTORE",c.name,c.priority);
    return;
  }
  // Priority changes can make a higher-ranked shed load more important than
  // a currently running load. Release only lower-ranked unlocked capacity.
  int victim=replacementVictim(plan,3,i,total,budget);
  if(victim>=0){shedForBudget(victim,now);budgetState="priority_rebalance";}
}
// Rearm only a requested load tripped solely by a user-configured threshold,
 // after that exact threshold is explicitly corrected. No periodic fault retries.
void rearmCorrected(Channel &c){
  if(!c.configTrip||!c.correctionAuthorized||!c.wanted||!c.faultMeasured||
     !allOnline||!supplyReady||!c.online||c.enabled||fabsf(c.current)>.005f||
     c.faultVoltage<SUPPLY_MIN_V||c.faultVoltage>SUPPLY_MAX_V||
     !correctedThreshold(fabsf(c.faultCurrent),c.faultPower,c.limit,c.wattLimit,BENCH_MAX_A))return;
  c.lastOnPower=fmaxf(c.lastOnPower,c.faultPower);
  c.fault="";c.faultMeasured=false;c.configTrip=false;c.correctionAuthorized=false;c.manualRestart=false;c.shed=true;
  persistState();Serial.printf("CONFIG CORRECTED %s: queued for safe recovery\n",c.name);
}
const char* scheduleStatus(int i,int minute){
  Channel &c=channels[i];
  if(!windows[i].enabled)return "disabled";
  if(storageFault)return "storage_fault";
  if(minute<0)return "waiting_clock";
  if(!scheduleAllows(i,minute))return "scheduled_off";
  if(!automatic)return "paused_manual";
  if(c.fault[0])return "fault";
  if(!supplyReady||!allOnline)return "waiting_supply";
  if(c.enabled)return "on";
  if(!c.wanted||c.manualRestart)return "not_requested";
  if(restoreNeed(c)>budget-restoreMargin(budget))return "waiting_capacity";
  return "waiting_priority_or_capacity";
}
String jsonBool(bool v){return v?"true":"false";}
String json(){
  String s="{\"firmware\":\"0.13-3load-r6\",\"uptime_ms\":"+String(millis());
  s+=",\"control_enabled\":"+jsonBool(strlen(SEMS_CONTROL_TOKEN)>=24)+",\"tariff\":"+String(rate,4);
  double wh=0;for(auto &c:channels)wh+=c.wh;
  s+=",\"energy_wh\":"+String(wh,6)+",\"energy_kwh\":"+String(wh/1000.0,9)+",\"energy_cost\":"+String(wh/1000.0*rate,8);
  s+=",\"mode\":\""+String(automatic?"AUTO":"MANUAL")+"\",\"power_budget_w\":"+String(budget,3);
  s+=",\"sensor_fault\":"+jsonBool(!allOnline)+",\"total_power_w\":"+(allOnline?String(total,3):String("null"));
  s+=",\"supply_ready\":"+jsonBool(supplyReady)+",\"supply_state\":\""+String(supplyState)+"\",\"restart_reason\":\""+String(restartReason)+"\",\"power_interruptions\":"+String(powerInterruptions);
  s+=",\"auto_recovery_pending\":"+jsonBool(recoveryPending);
  s+=",\"clock_epoch\":"+String((unsigned long)time(nullptr))+",\"clock_valid\":"+jsonBool(localMinute()>=0)+",\"clock_local_minute\":"+String(localMinute())+",\"storage_fault\":"+jsonBool(storageFault);
  s+=",\"priority_window\":{\"enabled\":"+jsonBool(rankWindow.enabled)+",\"start\":"+String(rankWindow.start)+",\"end\":"+String(rankWindow.end)+",\"ranks\":["+String(timedRanks[0])+","+String(timedRanks[1])+","+String(timedRanks[2])+"]}";
  s+=",\"budget_state\":\""+String(!supplyReady?"supply_interlock":automatic?budgetState:"manual")+"\"";
  s+=",\"next_shed_channel\":"+String(nextShedChannel)+",\"overload_remaining_ms\":"+String(overloadRemaining);
  s+=",\"load_shedding_events\":"+String(events)+",\"sensors\":[";
  for(int i=0;i<3;i++){
    Channel &c=channels[i];if(i)s+=",";
    s+="{\"address\":\"0x"+String(c.address,HEX)+"\",\"name\":\""+String(c.name)+"\"";
    s+=",\"online\":"+jsonBool(c.online)+",\"enabled\":"+jsonBool(c.enabled);
    s+=",\"locked\":"+jsonBool(c.locked)+",\"shed\":"+jsonBool(c.shed)+",\"priority\":"+String(c.priority);
    s+=",\"base_priority\":"+String(baseRanks[i])+",\"schedule\":{\"enabled\":"+jsonBool(windows[i].enabled)+",\"start\":"+String(windows[i].start)+",\"end\":"+String(windows[i].end)+",\"status\":\""+scheduleStatus(i,localMinute())+"\"}";
    s+=",\"restore_estimate_w\":"+String(restoreNeed(c),3);
    s+=",\"gpio\":"+String(c.pin)+",\"expected_w\":"+String(c.expected,3)+",\"estimated_current_a\":"+(c.online&&c.voltage>0.1f?String(c.expected/c.voltage,4):String("null"));
    s+=",\"load_disconnected\":"+jsonBool(c.disconnected)+",\"energy_kwh\":"+String(c.wh/1000.0,9)+",\"energy_cost\":"+String(c.wh/1000.0*rate,8);
    s+=",\"fault\":\""+String(c.fault)+"\",\"config_trip\":"+jsonBool(c.configTrip)+",\"max_current_a\":"+String(c.limit,3);
    s+=",\"bench_current_ceiling_a\":"+String(BENCH_MAX_A,3)+",\"effective_current_limit_a\":"+String(fminf(c.limit,BENCH_MAX_A),3);
    s+=",\"manual_restart_required\":"+jsonBool(c.manualRestart);
    s+=",\"requested\":"+jsonBool(c.wanted)+",\"max_power_w\":"+String(c.wattLimit,3);
    s+=",\"profile_auto\":"+jsonBool(c.profileAuto)+",\"profile_valid\":"+jsonBool(c.profileValid);
    s+=",\"profile_kind\":\""+String(c.profile)+"\",\"profile_status\":\""+String(c.fault[0]?"fault":!c.profileAuto?"manual":!c.enabled?(c.profileValid?"last_known":"off_unverified"):c.profileValid?"learned":"learning")+"\"";
    s+=",\"profile_voltage_v\":"+(c.profileValid?String(c.learnedV,3):String("null"));
    s+=",\"profile_current_a\":"+(c.profileValid?String(c.learnedI,4):String("null"));
    s+=",\"profile_power_w\":"+(c.profileValid?String(c.learnedP,3):String("null"));
    s+=",\"min_voltage_v\":"+String(c.voltageMin,3)+",\"max_voltage_v\":"+String(c.voltageMax,3);
    s+=",\"voltage_warning\":"+jsonBool(c.online&&((c.voltageMin>0&&c.voltage<c.voltageMin)||(c.voltageMax>0&&c.voltage>c.voltageMax)));
    s+=",\"off_current_warning\":"+jsonBool(c.online&&!c.enabled&&fabsf(c.current)>0.005f);
    s+=",\"fault_current_a\":"+(c.faultMeasured?String(c.faultCurrent,4):String("null"));
    s+=",\"fault_voltage_v\":"+(c.faultMeasured?String(c.faultVoltage,3):String("null"));
    s+=",\"fault_power_w\":"+(c.faultMeasured?String(c.faultPower,3):String("null"));
    s+=",\"voltage_v\":"+(c.online?String(c.voltage,3):String("null"));
    s+=",\"current_a\":"+(c.online?String(c.current,4):String("null"));
    s+=",\"power_w\":"+(c.online?String(c.power,3):String("null"));
    s+=",\"energy_wh\":"+String(c.wh,6)+",\"peak_power_w\":"+String(c.peak,3)+"}";
  }
  return s+"]}";
}
bool number(String s,float &v){
  s.trim();const char* start=s.c_str();char* end;v=strtof(start,&end);
  return end!=start&&*end=='\0'&&isfinite(v);
}
bool command(String line){
  line.trim();line.toUpperCase();
  if(line.startsWith("CLOCK ")){
    unsigned long epoch=0;char extra;
    if(sscanf(line.c_str(),"CLOCK %lu %c",&epoch,&extra)!=1||epoch<1704067200UL||epoch>4102444800UL)return false;
    setenv("TZ",LOCAL_TZ,1);tzset();
    struct timeval tv{(time_t)epoch,0};
    if(settimeofday(&tv,nullptr)!=0)return false;
    enforceScheduleOff();return true;
  }
  if(line.startsWith("SCHEDULE ")){
    int id,on,start,end;char extra;
    if(sscanf(line.c_str(),"SCHEDULE %d %d %d %d %c",&id,&on,&start,&end,&extra)!=4||id<1||id>3||(on!=0&&on!=1)||!validWindow(start,end))return false;
    if(storageFault)return false;
    Channel &c=channels[id-1];DailyWindow &w=windows[id-1];
    const bool wasEnabled=w.enabled;w.enabled=on;w.start=start;w.end=end;
    // Enabling a daily window is an explicit request to operate this channel.
    if(on&&!c.fault[0]){c.wanted=true;c.manualRestart=false;c.shed=!c.enabled;}
    if(!on&&wasEnabled){output(c,false);c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;}
    // Apply the new OFF window immediately, before acknowledgement or flash write.
    enforceScheduleOff();
    persistState();return !storageFault;
  }
  if(line.startsWith("RANKWINDOW ")){
    int on,start,end,a,b,c;char extra;
    if(sscanf(line.c_str(),"RANKWINDOW %d %d %d %d %d %d %c",&on,&start,&end,&a,&b,&c,&extra)!=6||(on!=0&&on!=1)||!validWindow(start,end)||!validRanks(a,b,c)||storageFault)return false;
    rankWindow.enabled=on;rankWindow.start=start;rankWindow.end=end;timedRanks[0]=a;timedRanks[1]=b;timedRanks[2]=c;persistState();return !storageFault;
  }
  if(line=="PING"){Serial.println("PONG");return true;}
  if(line=="START"){stream=true;return true;}
  if(line=="PAUSE"){stream=false;return true;}
  if(line=="HELP"){Serial.println("PING, READ, SCAN, START, PAUSE, LOAD n ON/OFF, TEST n, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3, PRIORITIES a b c, CLOCK epoch, SCHEDULE id enabled start end, RANKWINDOW enabled start end a b c, REARM n, CURRENT n A, EXPECT n W, PROFILE n AUTO/MANUAL, POWER n W, VMIN n V, VMAX n V, BUDGET W, BUDGETAUTO W, RATE, AUTO, MANUAL, STOP");return true;}
  if(line=="STOP"){stream=false;stopAll();Serial.println("All outputs OFF");return true;}
  if(line=="READ"||line=="JSON"||line=="STATUS"){Serial.println(json());return true;}
  if(line=="SCAN"){sample();Serial.println(json());return true;}
  if(line=="AUTO"){sample();if(storageFault||!supplyReady||!allOnline)return false;automatic=true;armScheduledRequests();manage();Serial.println(automatic?"AUTO enabled; only requested loads eligible":"Supply not ready or sensor fault");return automatic;}
  if(line=="MANUAL"){automatic=false;over=false;recoveryPending=false;for(auto &c:channels){if(c.shed||c.fault[0])c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;}Serial.println("MANUAL; pending budget restorations cancelled");return true;}
  if(line.startsWith("PRIORITIES ")){
    String arg=line.substring(11);
    if(arg.length()==5&&arg[1]==' '&&arg[3]==' '){
      int a=arg[0]-'0',b=arg[2]-'0',c=arg[4]-'0';
      if(validRanks(a,b,c)){
        baseRanks[0]=a;baseRanks[1]=b;baseRanks[2]=c;for(int i=0;i<3;i++)channels[i].priority=baseRanks[i];over=false;
        Serial.printf("PRIORITIES %d %d %d\n",a,b,c);return true;
      }
    }
    Serial.println("Rejected: priorities must be unique 1, 2, 3");return false;
  }
  if(line.startsWith("BUDGETAUTO ")||line.startsWith("BUDGET ")){
    bool enableAuto=line.startsWith("BUDGETAUTO ");float v;
    if(number(line.substring(enableAuto?11:7),v)&&v>=0.10f&&v<=10.0f){
      if(enableAuto){sample();if(storageFault||!supplyReady||!allOnline){Serial.println("Rejected: supply interlock active");return false;}}
      if(fabsf(budget-v)>0.00001f||(enableAuto&&!automatic))over=false;
      budget=v;if(enableAuto){automatic=true;armScheduledRequests();}
      manage();Serial.printf("BUDGET %.3f W; mode %s\n",budget,automatic?"AUTO":"MANUAL");return true;
    }
  }
  if(line.startsWith("RATE ")){float v;if(number(line.substring(5),v)&&v>=0&&v<=10){rate=v;Serial.println("OK");return true;}}
  // LOAD n ON/OFF, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3,
  // CURRENT n amps, EXPECT n watts (measured increment including startup margin).
  int first=line.indexOf(' '),second=line.indexOf(' ',first+1);
  if(first>0){
    String op=line.substring(0,first),idText=second<0?line.substring(first+1):line.substring(first+1,second);
    if(idText=="1"||idText=="2"||idText=="3"){
      Channel &c=channels[idText.toInt()-1];String arg=second<0?"":line.substring(second+1);
      float value;
      if(op=="LOAD"&&arg=="OFF"){windows[idText.toInt()-1].enabled=false;output(c,false);c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;Serial.println("OK");return true;}
      if(op=="TEST"&&arg==""){sample();if(!supplyReady){Serial.println("Rejected: supply not ready");return false;}if(!automatic&&!c.enabled&&canEnable(c)&&scheduleAllows(idText.toInt()-1,localMinute())){invalidateProfile(c);c.wanted=false;c.shed=false;output(c,true);c.testing=true;c.testUntil=millis()+TEST_MS;Serial.println("OK; 5 second test");return true;}}
      if(op=="LOAD"&&arg=="ON"){sample();if(!supplyReady){Serial.println("Rejected: supply not ready; check unswitched bus voltage");return false;}if(canEnable(c)){
        if(storageFault)return false;if(!c.enabled)invalidateProfile(c);c.testing=false;c.manualRestart=false;c.wanted=true;c.shed=false;if(!scheduleAllows(idText.toInt()-1,localMinute())||(automatic&&rankWindow.enabled&&localMinute()<0))c.shed=true;else output(c,true);Serial.println("OK");return true;}}
      if(op=="REARM"&&arg==""){
        sample();
        if(storageFault||!automatic||!supplyReady||!allOnline||!c.online||c.enabled||!c.wanted||!c.fault[0]||fabsf(c.current)>.005f||(c.wattLimit>0&&c.power>c.wattLimit))return false;
        // Explicit operator confirmation after inspecting the circuit. No repeated retries.
        c.fault="";c.faultMeasured=false;c.configTrip=false;c.correctionAuthorized=false;c.manualRestart=false;c.shed=true;
        persistState();return !storageFault;
      }
      if(op=="CLEAR"&&arg==""){sample();if(allOnline&&c.online&&!c.enabled&&fabsf(c.current)<=0.005f&&(c.wattLimit==0||c.power<=c.wattLimit)){c.fault="";c.faultMeasured=false;c.configTrip=false;c.correctionAuthorized=false;c.wanted=false;c.shed=false;Serial.println("OK; load remains OFF");return true;}}
      if(op=="LOCK"&&(arg=="ON"||arg=="OFF")){c.locked=arg=="ON";Serial.println("OK");return true;}
      if(op=="PRIORITY"&&(arg=="1"||arg=="2"||arg=="3")){
        int ranks[3]={baseRanks[0],baseRanks[1],baseRanks[2]};
        if(!swapRank(ranks,idText.toInt()-1,arg.toInt()))return false;
        for(int i=0;i<3;i++){baseRanks[i]=ranks[i];channels[i].priority=ranks[i];}over=false;
        Serial.printf("PRIORITIES %d %d %d\n",ranks[0],ranks[1],ranks[2]);return true;
      }
      if(op=="CURRENT"&&number(arg,value)&&value>=0.01f&&value<=HARD_MAX_A){
        const bool relaxed=value>c.limit;c.limit=value;sample();
        if(relaxed&&c.configTrip&&strcmp(c.fault,"overcurrent")==0)c.correctionAuthorized=true;
        manage();Serial.println("OK");return true;}
      if(op=="POWER"&&number(arg,value)&&value>=0&&value<=2){
        const bool relaxed=c.wattLimit>0&&(value==0||value>c.wattLimit);c.wattLimit=value;sample();
        if(relaxed&&c.configTrip&&strcmp(c.fault,"power_limit")==0)c.correctionAuthorized=true;
        manage();Serial.println("OK");return true;}
      if(op=="VMIN"&&number(arg,value)&&value>=0&&value<=6&&(value==0||c.voltageMax==0||value<=c.voltageMax)){c.voltageMin=value;Serial.println("OK");return true;}
      if(op=="VMAX"&&number(arg,value)&&value>=0&&value<=6&&(value==0||c.voltageMin==0||value>=c.voltageMin)){c.voltageMax=value;Serial.println("OK");return true;}
      if(op=="PROFILE"&&(arg=="AUTO"||arg=="MANUAL")){if(c.profileAuto!=(arg=="AUTO")){c.profileAuto=arg=="AUTO";invalidateProfile(c);}Serial.println("OK");return true;}
      if(op=="EXPECT"&&number(arg,value)&&value>=0&&value<=10){c.profileAuto=false;invalidateProfile(c);c.expected=value;Serial.println("OK; manual expected watts");return true;}
    }
  }
  Serial.println("Rejected. Commands: READ, SCAN, LOAD n ON/OFF, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3, PRIORITIES a b c, CURRENT n A, EXPECT n W, PROFILE n AUTO/MANUAL, POWER n W, VMIN n V, VMAX n V, BUDGET W, BUDGETAUTO W, AUTO, MANUAL, STOP");
  return false;
}
void setup(){
  for(auto &c:channels){digitalWrite(c.pin,LOW);pinMode(c.pin,OUTPUT);digitalWrite(c.pin,LOW);}
  Serial.begin(115200);setenv("TZ",LOCAL_TZ,1);tzset();restoreState();Wire.begin(SDA_PIN,SCL_PIN,100000);Wire.setTimeOut(50);sample();
  server.on("/api/telemetry",HTTP_GET,[](){server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",json());});
  const char* headers[]={"X-SEMS-Token"};server.collectHeaders(headers,1);
  server.on("/api/command",HTTP_POST,[](){
    if(strlen(SEMS_CONTROL_TOKEN)<24||server.header("X-SEMS-Token")!=SEMS_CONTROL_TOKEN){server.send(403,"application/json","{\"ok\":false,\"error\":\"Control disabled or unauthorized\"}");return;}
    String line=server.arg("plain");
    if(line.length()==0||line.length()>100||line.indexOf('\n')>=0||line.indexOf('\r')>=0){server.send(400,"application/json","{\"ok\":false}");return;}
    bool ok=command(line);if(ok)persistState();sample();manage();server.send(ok&&!storageFault?200:409,"application/json",json());
  });
  if(strlen(WIFI_SSID)){
    WiFi.mode(WIFI_STA);WiFi.begin(WIFI_SSID,WIFI_PASSWORD);wifiAt=millis();
  }else if(strlen(SEMS_AP_PASSWORD)>=8){
    WiFi.mode(WIFI_AP);apMode=WiFi.softAP("SEMS-Prototype",SEMS_AP_PASSWORD);
    if(apMode){server.begin();serverStarted=true;Serial.print("http://");Serial.print(WiFi.softAPIP());Serial.println("/api/telemetry");}
  }
  Serial.println("SEMS v0.13-r6 ready; outputs initially OFF; saved AUTO requests resume after checks. READ for telemetry.");
}
void loop(){
  static String buffer;static bool overflow=false;
  // Limit serial work per iteration to preserve sampling.
  for(int n=0;n<64&&Serial.available();n++){
    char c=Serial.read();if(c=='\r'||c=='\n'){if(!overflow&&buffer.length()){if(command(buffer))persistState();sample();manage();}buffer="";overflow=false;}
    else if(buffer.length()<100&&!overflow)buffer+=c;else overflow=true;
  }
  // Check clock boundaries even when sampling or the network is not due.
  enforceScheduleOff();
  if(millis()-sampleAt>=SAMPLE_MS){sample();manage();}
  if(stream&&millis()-reportAt>=REPORT_MS){reportAt=millis();Serial.println(json());}
  if(apMode)server.handleClient();
  else if(strlen(WIFI_SSID)){
    if(WiFi.status()==WL_CONNECTED){if(!ntpStarted){configTzTime(LOCAL_TZ,"pool.ntp.org","time.nist.gov");ntpStarted=true;}if(!serverStarted){server.begin();serverStarted=true;Serial.print("http://");Serial.print(WiFi.localIP());Serial.println("/api/telemetry");}server.handleClient();}
    else{if(serverStarted){server.stop();serverStarted=false;}if(millis()-wifiAt>=15000){wifiAt=millis();WiFi.reconnect();}}
  }
  delay(2);
}
