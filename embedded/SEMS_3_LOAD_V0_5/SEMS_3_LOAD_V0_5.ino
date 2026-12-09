#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <math.h>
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
constexpr uint32_t SAMPLE_MS=100, OVERLOAD_MS=3000, OFF_MS=3000;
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
    if(changed)Serial.printf("PROFILE %s: auto matching complete, %.3f V %.4f A %.3f W; expected %.3f W\n",c.name,v,i,p,c.expected);
  }else{invalidateProfile(c);}
  resetProfileWindow(c);
}
void output(Channel &c,bool on){
  if(c.enabled!=on){digitalWrite(c.pin,on?HIGH:LOW);c.enabled=on;c.changed=millis();c.lowActive=false;c.disconnected=false;resetProfileWindow(c);if(!on)c.testing=false;}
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
  if(!c.configTrip)c.wanted=false;
  c.shed=false;
  // Preserve the pre-trip estimate for budget admission after a corrected setting.
  resetProfileWindow(c);
}
void stopAll(){
  automatic=false;over=false;recoveryPending=false;
  for(auto &c:channels){output(c,false);c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;}
}
// Only a voltage excursion in AUTO is recoverable. Sensor loss, sampling gaps,
 // explicit STOP, and latched electrical faults require deliberate rearm.
void inhibitForSupply(const char* reason){
  bool recoverable=strcmp(reason,"supply_out_of_range")==0&&(automatic||recoveryPending);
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
    if(!c.online){allOnline=false;busGood=false;c.previousValid=false;trip(c,"sensor_offline");inhibitForSupply("sensor_unavailable");continue;}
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
void rearmCorrected(Channel &c);
void manage(){
  nextShedChannel=0;overloadRemaining=0;
  if(!allOnline||!supplyReady){over=false;budgetState="supply_interlock";return;}
  if(!automatic){over=false;budgetState="manual";return;}
  uint32_t now=millis();
  for(auto &c:channels)rearmCorrected(c);
  PriorityLoad plan[3];
  for(int i=0;i<3;i++){
    Channel &c=channels[i];
    float need=fmaxf(c.expected,c.lastOnPower*1.05f);
    if(need<=0&&c.shed&&c.wanted)need=c.voltage*fminf(c.limit,BENCH_MAX_A);
    bool pending=c.shed&&c.wanted&&!c.manualRestart&&canEnable(c)&&need>0;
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
  if(now-c.changed<OFF_MS||now-lastBudgetSwitch<OVERLOAD_MS)return;
  if(canRestore(total,plan[i].restoreWatts,budget)){
    output(c,true);c.shed=false;lastBudgetSwitch=now;budgetState="restoring";
    Serial.printf("BUDGET RESTORE %s: priority %u\n",c.name,c.priority);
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
  Serial.printf("CONFIG CORRECTED %s: queued for safe recovery\n",c.name);
}
String jsonBool(bool v){return v?"true":"false";}
String json(){
  String s="{\"firmware\":\"0.13-3load-r3\",\"uptime_ms\":"+String(millis());
  s+=",\"control_enabled\":"+jsonBool(strlen(SEMS_CONTROL_TOKEN)>=24)+",\"tariff\":"+String(rate,4);
  double wh=0;for(auto &c:channels)wh+=c.wh;
  s+=",\"energy_wh\":"+String(wh,6)+",\"energy_kwh\":"+String(wh/1000.0,9)+",\"energy_cost\":"+String(wh/1000.0*rate,8);
  s+=",\"mode\":\""+String(automatic?"AUTO":"MANUAL")+"\",\"power_budget_w\":"+String(budget,3);
  s+=",\"sensor_fault\":"+jsonBool(!allOnline)+",\"total_power_w\":"+(allOnline?String(total,3):String("null"));
  s+=",\"supply_ready\":"+jsonBool(supplyReady)+",\"supply_state\":\""+String(supplyState)+"\",\"restart_reason\":\""+String(restartReason)+"\",\"power_interruptions\":"+String(powerInterruptions);
  s+=",\"auto_recovery_pending\":"+jsonBool(recoveryPending);
  s+=",\"budget_state\":\""+String(!supplyReady?"supply_interlock":automatic?budgetState:"manual")+"\"";
  s+=",\"next_shed_channel\":"+String(nextShedChannel)+",\"overload_remaining_ms\":"+String(overloadRemaining);
  s+=",\"load_shedding_events\":"+String(events)+",\"sensors\":[";
  for(int i=0;i<3;i++){
    Channel &c=channels[i];if(i)s+=",";
    s+="{\"address\":\"0x"+String(c.address,HEX)+"\",\"name\":\""+String(c.name)+"\"";
    s+=",\"online\":"+jsonBool(c.online)+",\"enabled\":"+jsonBool(c.enabled);
    s+=",\"locked\":"+jsonBool(c.locked)+",\"shed\":"+jsonBool(c.shed)+",\"priority\":"+String(c.priority);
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
  if(line=="PING"){Serial.println("PONG");return true;}
  if(line=="START"){stream=true;return true;}
  if(line=="PAUSE"){stream=false;return true;}
  if(line=="HELP"){Serial.println("PING, READ, SCAN, START, PAUSE, LOAD n ON/OFF, TEST n, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3, PRIORITIES a b c, CURRENT n A, EXPECT n W, PROFILE n AUTO/MANUAL, POWER n W, VMIN n V, VMAX n V, BUDGET W, BUDGETAUTO W, RATE, AUTO, MANUAL, STOP");return true;}
  if(line=="STOP"){stream=false;stopAll();Serial.println("All outputs OFF");return true;}
  if(line=="READ"||line=="JSON"||line=="STATUS"){Serial.println(json());return true;}
  if(line=="SCAN"){sample();Serial.println(json());return true;}
  if(line=="AUTO"){sample();if(!supplyReady||!allOnline)return false;automatic=true;manage();Serial.println(automatic?"AUTO enabled; only requested loads eligible":"Supply not ready or sensor fault");return automatic;}
  if(line=="MANUAL"){automatic=false;over=false;recoveryPending=false;for(auto &c:channels){if(c.shed||c.configTrip)c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;}Serial.println("MANUAL; pending budget restorations cancelled");return true;}
  if(line.startsWith("PRIORITIES ")){
    String arg=line.substring(11);
    if(arg.length()==5&&arg[1]==' '&&arg[3]==' '){
      int a=arg[0]-'0',b=arg[2]-'0',c=arg[4]-'0';
      if(validRanks(a,b,c)){
        channels[0].priority=a;channels[1].priority=b;channels[2].priority=c;over=false;
        Serial.printf("PRIORITIES %d %d %d\n",a,b,c);return true;
      }
    }
    Serial.println("Rejected: priorities must be unique 1, 2, 3");return false;
  }
  if(line.startsWith("BUDGETAUTO ")||line.startsWith("BUDGET ")){
    bool enableAuto=line.startsWith("BUDGETAUTO ");float v;
    if(number(line.substring(enableAuto?11:7),v)&&v>=0.10f&&v<=10.0f){
      if(enableAuto){sample();if(!supplyReady||!allOnline){Serial.println("Rejected: supply interlock active");return false;}}
      if(fabsf(budget-v)>0.00001f||(enableAuto&&!automatic))over=false;
      budget=v;if(enableAuto)automatic=true;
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
      if(op=="LOAD"&&arg=="OFF"){output(c,false);c.wanted=false;c.shed=false;c.configTrip=false;c.correctionAuthorized=false;Serial.println("OK");return true;}
      if(op=="TEST"&&arg==""){sample();if(!supplyReady){Serial.println("Rejected: supply not ready");return false;}if(!automatic&&!c.enabled&&canEnable(c)){invalidateProfile(c);c.wanted=false;c.shed=false;output(c,true);c.testing=true;c.testUntil=millis()+TEST_MS;Serial.println("OK; 5 second test");return true;}}
      if(op=="LOAD"&&arg=="ON"){sample();if(!supplyReady){Serial.println("Rejected: supply not ready; check unswitched bus voltage");return false;}if(canEnable(c)){
        if(!c.enabled)invalidateProfile(c);c.testing=false;c.manualRestart=false;c.wanted=true;c.shed=false;output(c,true);Serial.println("OK");return true;}}
      if(op=="CLEAR"&&arg==""){sample();if(allOnline&&c.online&&!c.enabled&&fabsf(c.current)<=0.005f&&(c.wattLimit==0||c.power<=c.wattLimit)){c.fault="";c.faultMeasured=false;c.configTrip=false;c.correctionAuthorized=false;c.wanted=false;c.shed=false;Serial.println("OK; load remains OFF");return true;}}
      if(op=="LOCK"&&(arg=="ON"||arg=="OFF")){c.locked=arg=="ON";Serial.println("OK");return true;}
      if(op=="PRIORITY"&&(arg=="1"||arg=="2"||arg=="3")){
        int ranks[3]={channels[0].priority,channels[1].priority,channels[2].priority};
        if(!swapRank(ranks,idText.toInt()-1,arg.toInt()))return false;
        for(int i=0;i<3;i++)channels[i].priority=ranks[i];over=false;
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
  Serial.begin(115200);Wire.begin(SDA_PIN,SCL_PIN,100000);Wire.setTimeOut(50);sample();
  server.on("/api/telemetry",HTTP_GET,[](){server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",json());});
  const char* headers[]={"X-SEMS-Token"};server.collectHeaders(headers,1);
  server.on("/api/command",HTTP_POST,[](){
    if(strlen(SEMS_CONTROL_TOKEN)<24||server.header("X-SEMS-Token")!=SEMS_CONTROL_TOKEN){server.send(403,"application/json","{\"ok\":false,\"error\":\"Control disabled or unauthorized\"}");return;}
    String line=server.arg("plain");
    if(line.length()==0||line.length()>100||line.indexOf('\n')>=0||line.indexOf('\r')>=0){server.send(400,"application/json","{\"ok\":false}");return;}
    bool ok=command(line);sample();manage();server.send(ok?200:409,"application/json",json());
  });
  if(strlen(WIFI_SSID)){
    WiFi.mode(WIFI_STA);WiFi.begin(WIFI_SSID,WIFI_PASSWORD);wifiAt=millis();
  }else if(strlen(SEMS_AP_PASSWORD)>=8){
    WiFi.mode(WIFI_AP);apMode=WiFi.softAP("SEMS-Prototype",SEMS_AP_PASSWORD);
    if(apMode){server.begin();serverStarted=true;Serial.print("http://");Serial.print(WiFi.softAPIP());Serial.println("/api/telemetry");}
  }
  Serial.println("SEMS v0.13-r3 ready; all MOSFETs OFF. Supply must qualify; explicit LOAD ON required. READ for telemetry.");
}
void loop(){
  static String buffer;static bool overflow=false;
  // Limit serial work per iteration to preserve sampling.
  for(int n=0;n<64&&Serial.available();n++){
    char c=Serial.read();if(c=='\r'||c=='\n'){if(!overflow&&buffer.length()){command(buffer);sample();manage();}buffer="";overflow=false;}
    else if(buffer.length()<100&&!overflow)buffer+=c;else overflow=true;
  }
  if(millis()-sampleAt>=SAMPLE_MS){sample();manage();}
  if(stream&&millis()-reportAt>=REPORT_MS){reportAt=millis();Serial.println(json());}
  if(apMode)server.handleClient();
  else if(strlen(WIFI_SSID)){
    if(WiFi.status()==WL_CONNECTED){if(!serverStarted){server.begin();serverStarted=true;Serial.print("http://");Serial.print(WiFi.localIP());Serial.println("/api/telemetry");}server.handleClient();}
    else{if(serverStarted){server.stop();serverStarted=false;}if(millis()-wifiAt>=15000){wifiAt=millis();WiFi.reconnect();}}
  }
  delay(2);
}
