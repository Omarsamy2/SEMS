#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <math.h>
#if __has_include("secrets.h")
#include "secrets.h"
#else
const char* WIFI_SSID = "";
const char* WIFI_PASSWORD = "";
#endif

// SEMS v0.8: confirmed GPIO4/5/6 wiring. Low-voltage DC prototype only.
#ifndef SEMS_CONTROL_TOKEN
#define SEMS_CONTROL_TOKEN ""
#endif
#ifndef SEMS_AP_PASSWORD
#define SEMS_AP_PASSWORD ""
#endif
// Active-high logic-level MOSFET gates; external pulldowns required.
constexpr int SDA_PIN=8,SCL_PIN=9;
constexpr uint32_t SAMPLE_MS=500, OVERLOAD_MS=3000, OFF_MS=10000;
constexpr float HARD_MAX_A=5.0f; // maximum configured channel rating
constexpr float BENCH_MAX_A=0.25f; // independent provisional prototype software trip; not a fuse
float budget=0.70f, rate=0.15f;
bool stream=false, apMode=false;
uint32_t reportAt=0;
constexpr uint32_t REPORT_MS=1000, DISCONNECT_MS=3000, TEST_MS=5000;
bool automatic=false, allOnline=false, over=false, serverStarted=false;
uint32_t overSince=0, sampleAt=0, wifiAt=0, events=0;
float total=0;
WebServer server(80);
struct Channel {
  uint8_t address,pin,priority;
  const char* name;
  bool enabled=false, online=false, locked=false, shed=false, wanted=false, previousValid=false;
  const char* fault="";
  float voltage=0,current=0,power=0,previousPower=0,peak=0;
  float limit=HARD_MAX_A, expected=0, wattLimit=0, voltageMin=0, voltageMax=0;
  float faultCurrent=0,faultVoltage=0,faultPower=0;
  bool faultMeasured=false;
  double wh=0;
  uint32_t changed=0, lowSince=0, testUntil=0;
  bool lowActive=false, disconnected=false, testing=false;
  float lastOnPower=0;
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
void output(Channel &c,bool on){
  if(c.enabled!=on){digitalWrite(c.pin,on?HIGH:LOW);c.enabled=on;c.changed=millis();c.lowActive=false;c.disconnected=false;if(!on)c.testing=false;}
}
void trip(Channel &c,const char* reason){
  if(c.fault[0]==0){
    c.fault=reason;c.faultMeasured=c.online;
    c.faultCurrent=c.current;c.faultVoltage=c.voltage;c.faultPower=c.power;
    Serial.printf("FAULT %s: %s, V=%.3f I=%.4f P=%.3f\n",c.name,reason,c.voltage,c.current,c.power);
  }
  output(c,false);c.wanted=false;c.shed=false;
}
void stopAll(){
  automatic=false;over=false;
  for(auto &c:channels){output(c,false);c.wanted=false;c.shed=false;}
}
void sample(){
  uint32_t now=millis(),dt=now-sampleAt;
  bool integrate=sampleAt!=0&&dt<=2000;
  sampleAt=now;allOnline=true;total=0;
  for(auto &c:channels){
    c.online=readChannel(c);
    if(!c.online){allOnline=false;c.previousValid=false;trip(c,"sensor_offline");continue;}
    if(integrate&&c.previousValid)c.wh+=(c.previousPower+c.power)*0.5*dt/3600000.0;
    c.previousPower=c.power;c.previousValid=true;c.peak=fmaxf(c.peak,c.power);total+=c.power;
    if(fabsf(c.current)>c.limit)trip(c,"overcurrent");
    else if(fabsf(c.current)>BENCH_MAX_A)trip(c,"bench_overcurrent");
    else if(c.wattLimit>0&&c.power>c.wattLimit)trip(c,"power_limit");
    // Only flag a suspected open load when rated/measured consumption warrants it.
    // Current below 5 mA for 3 s while commanded ON is an advisory, not proof.
    if(c.enabled&&fmaxf(c.expected,c.lastOnPower)>=0.05f&&fabsf(c.current)<0.005f){
      if(!c.lowActive){c.lowActive=true;c.lowSince=now;}
      if(now-c.lowSince>=DISCONNECT_MS)c.disconnected=true;
    }else{c.lowActive=false;c.disconnected=false;}
    if(c.enabled&&c.power>=0.02f)c.lastOnPower=fmaxf(c.lastOnPower,c.power);
    if(c.testing&&(int32_t)(now-c.testUntil)>=0){output(c,false);c.wanted=false;c.shed=false;}
  }
  // Stop every output if aggregate consumption is unknown. Require deliberate rearm.
  if(!allOnline)stopAll();
}
bool canEnable(Channel &c){
  return allOnline&&c.online&&!c.fault[0]&&fabsf(c.current)<=fminf(c.limit,BENCH_MAX_A)&&(c.wattLimit==0||c.power<=c.wattLimit);
}
void manage(){
  if(!automatic||!allOnline){over=false;return;}
  uint32_t now=millis();
  if(total>budget){
    if(!over){over=true;overSince=now;}
    if(now-overSince<OVERLOAD_MS)return;
    Channel* candidate=nullptr;
    for(auto &c:channels)if(c.enabled&&!c.locked&&(!candidate||c.priority>candidate->priority||
      (c.priority==candidate->priority&&c.pin>candidate->pin)))candidate=&c;
    if(candidate){output(*candidate,false);candidate->shed=true;events++;over=false;}
    return; // locked loads can leave a budget warning; never bypass overcurrent/fault protection.
  }
  over=false;
  Channel* candidate=nullptr;
  for(auto &c:channels)if(c.shed&&c.wanted&&canEnable(c)&&fmaxf(c.expected,c.lastOnPower*1.2f)>0&&
     now-c.changed>=OFF_MS&&total<=fmaxf(0,budget-0.10f)&&total+fmaxf(c.expected,c.lastOnPower*1.2f)<=budget-0.02f&&
     (!candidate||c.priority<candidate->priority))candidate=&c;
  if(candidate){output(*candidate,true);candidate->shed=false;}
}
String jsonBool(bool v){return v?"true":"false";}
String json(){
  String s="{\"firmware\":\"0.8-3load\",\"uptime_ms\":"+String(millis());
  s+=",\"control_enabled\":"+jsonBool(strlen(SEMS_CONTROL_TOKEN)>=24)+",\"tariff\":"+String(rate,4);
  double wh=0;for(auto &c:channels)wh+=c.wh;
  s+=",\"energy_wh\":"+String(wh,6)+",\"energy_kwh\":"+String(wh/1000.0,9)+",\"energy_cost\":"+String(wh/1000.0*rate,8);
  s+=",\"mode\":\""+String(automatic?"AUTO":"MANUAL")+"\",\"power_budget_w\":"+String(budget,3);
  s+=",\"sensor_fault\":"+jsonBool(!allOnline)+",\"total_power_w\":"+(allOnline?String(total,3):String("null"));
  s+=",\"load_shedding_events\":"+String(events)+",\"sensors\":[";
  for(int i=0;i<3;i++){
    Channel &c=channels[i];if(i)s+=",";
    s+="{\"address\":\"0x"+String(c.address,HEX)+"\",\"name\":\""+String(c.name)+"\"";
    s+=",\"online\":"+jsonBool(c.online)+",\"enabled\":"+jsonBool(c.enabled);
    s+=",\"locked\":"+jsonBool(c.locked)+",\"shed\":"+jsonBool(c.shed)+",\"priority\":"+String(c.priority);
    s+=",\"gpio\":"+String(c.pin)+",\"expected_w\":"+String(c.expected,3)+",\"estimated_current_a\":"+(c.online&&c.voltage>0.1f?String(c.expected/c.voltage,4):String("null"));
    s+=",\"load_disconnected\":"+jsonBool(c.disconnected)+",\"energy_kwh\":"+String(c.wh/1000.0,9)+",\"energy_cost\":"+String(c.wh/1000.0*rate,8);
    s+=",\"fault\":\""+String(c.fault)+"\",\"max_current_a\":"+String(c.limit,3);
    s+=",\"bench_current_ceiling_a\":"+String(BENCH_MAX_A,3)+",\"effective_current_limit_a\":"+String(fminf(c.limit,BENCH_MAX_A),3);
    s+=",\"requested\":"+jsonBool(c.wanted)+",\"max_power_w\":"+String(c.wattLimit,3);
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
  if(line=="HELP"){Serial.println("PING, READ, SCAN, START, PAUSE, LOAD n ON/OFF, TEST n, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3, CURRENT n A, EXPECT n W, POWER n W, VMIN n V, VMAX n V, BUDGET W, RATE, AUTO, MANUAL, STOP");return true;}
  if(line=="STOP"){stream=false;stopAll();Serial.println("All outputs OFF");return true;}
  if(line=="READ"||line=="JSON"||line=="STATUS"){Serial.println(json());return true;}
  if(line=="SCAN"){sample();Serial.println(json());return true;}
  if(line=="AUTO"){sample();automatic=allOnline;Serial.println(automatic?"AUTO enabled; only requested loads eligible":"Sensor fault");return automatic;}
  if(line=="MANUAL"){automatic=false;over=false;for(auto &c:channels)c.shed=false;Serial.println("MANUAL");return true;}
  if(line.startsWith("BUDGET ")){float v;if(number(line.substring(7),v)&&v>=0.10f&&v<=10.0f){budget=v;over=false;Serial.println("OK");return true;}}
  if(line.startsWith("RATE ")){float v;if(number(line.substring(5),v)&&v>=0&&v<=10){rate=v;Serial.println("OK");return true;}}
  // LOAD n ON/OFF, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3,
  // CURRENT n amps, EXPECT n watts (measured increment including startup margin).
  int first=line.indexOf(' '),second=line.indexOf(' ',first+1);
  if(first>0){
    String op=line.substring(0,first),idText=second<0?line.substring(first+1):line.substring(first+1,second);
    if(idText=="1"||idText=="2"||idText=="3"){
      Channel &c=channels[idText.toInt()-1];String arg=second<0?"":line.substring(second+1);
      float value;
      if(op=="LOAD"&&arg=="OFF"){output(c,false);c.wanted=false;c.shed=false;Serial.println("OK");return true;}
      if(op=="TEST"&&arg==""){sample();if(!automatic&&!c.enabled&&canEnable(c)){c.wanted=false;c.shed=false;output(c,true);c.testing=true;c.testUntil=millis()+TEST_MS;Serial.println("OK; 5 second test");return true;}}
      if(op=="LOAD"&&arg=="ON"){sample();if(canEnable(c)){
        c.testing=false;c.wanted=true;c.shed=false;output(c,true);Serial.println("OK");return true;}}
      if(op=="CLEAR"&&arg==""){sample();if(allOnline&&c.online&&!c.enabled&&fabsf(c.current)<=0.005f&&(c.wattLimit==0||c.power<=c.wattLimit)){c.fault="";c.faultMeasured=false;Serial.println("OK; load remains OFF");return true;}}
      if(op=="LOCK"&&(arg=="ON"||arg=="OFF")){c.locked=arg=="ON";Serial.println("OK");return true;}
      if(op=="PRIORITY"&&(arg=="1"||arg=="2"||arg=="3")){c.priority=arg.toInt();Serial.println("OK");return true;}
      if(op=="CURRENT"&&number(arg,value)&&value>=0.01f&&value<=HARD_MAX_A){c.limit=value;if(c.online&&fabsf(c.current)>c.limit)trip(c,"overcurrent");else if(c.online&&fabsf(c.current)>BENCH_MAX_A)trip(c,"bench_overcurrent");Serial.println("OK");return true;}
      if(op=="POWER"&&number(arg,value)&&value>=0&&value<=2){c.wattLimit=value;if(c.online&&value>0&&c.power>value)trip(c,"power_limit");Serial.println("OK");return true;}
      if(op=="VMIN"&&number(arg,value)&&value>=0&&value<=6&&(value==0||c.voltageMax==0||value<=c.voltageMax)){c.voltageMin=value;Serial.println("OK");return true;}
      if(op=="VMAX"&&number(arg,value)&&value>=0&&value<=6&&(value==0||c.voltageMin==0||value>=c.voltageMin)){c.voltageMax=value;Serial.println("OK");return true;}
      if(op=="EXPECT"&&number(arg,value)&&value>=0&&value<=10){c.expected=value;Serial.println("OK");return true;}
    }
  }
  Serial.println("Rejected. Commands: READ, SCAN, LOAD n ON/OFF, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3, CURRENT n A, EXPECT n W, POWER n W, VMIN n V, VMAX n V, BUDGET W, AUTO, MANUAL, STOP");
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
    bool ok=command(line);sample();server.send(ok?200:409,"application/json",json());
  });
  if(strlen(WIFI_SSID)){
    WiFi.mode(WIFI_STA);WiFi.begin(WIFI_SSID,WIFI_PASSWORD);wifiAt=millis();
  }else if(strlen(SEMS_AP_PASSWORD)>=8){
    WiFi.mode(WIFI_AP);apMode=WiFi.softAP("SEMS-Prototype",SEMS_AP_PASSWORD);
    if(apMode){server.begin();serverStarted=true;Serial.print("http://");Serial.print(WiFi.softAPIP());Serial.println("/api/telemetry");}
  }
  Serial.println("SEMS 3-load prototype ready; all MOSFETs OFF. READ for telemetry.");
}
void loop(){
  static String buffer;static bool overflow=false;
  // Limit serial work per iteration to preserve sampling.
  for(int n=0;n<64&&Serial.available();n++){
    char c=Serial.read();if(c=='\r'||c=='\n'){if(!overflow&&buffer.length())command(buffer);buffer="";overflow=false;}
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
