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

// Low-voltage DC prototype only. Verify GPIO5/6 are free on your board.
// Active-high logic-level MOSFET gates; external pulldowns required.
constexpr int SDA_PIN=8,SCL_PIN=9;
constexpr uint32_t SAMPLE_MS=500, OVERLOAD_MS=3000, OFF_MS=10000;
constexpr float HARD_MAX_A=0.25f; // provisional bench ceiling, not hardware protection
float budget=0.70f, rate=0.15f;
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
  float limit=HARD_MAX_A, expected=0;
  double wh=0;
  uint32_t changed=0;
};
Channel channels[]={
  {0x40,4,1,"Cooling Fan"},
  {0x41,5,2,"Secondary Load"},
  {0x44,6,3,"Resistive Load"}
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
  c.current=(int16_t)i*0.00125f;c.voltage=v*0.00125f;c.power=p*0.01f;return true;
}
void output(Channel &c,bool on){
  if(c.enabled!=on){digitalWrite(c.pin,on?HIGH:LOW);c.enabled=on;c.changed=millis();}
}
void trip(Channel &c,const char* reason){
  if(c.fault[0]==0)Serial.printf("FAULT %s: %s\n",c.name,reason);
  output(c,false);c.fault=reason;c.wanted=false;c.shed=false;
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
  }
  // Stop every output if aggregate consumption is unknown. Require deliberate rearm.
  if(!allOnline)stopAll();
}
bool canEnable(Channel &c){
  return allOnline&&c.online&&!c.fault[0]&&fabsf(c.current)<=c.limit;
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
  for(auto &c:channels)if(c.shed&&c.wanted&&canEnable(c)&&c.expected>0&&
     now-c.changed>=OFF_MS&&total<=fmaxf(0,budget-0.10f)&&total+c.expected<=budget-0.02f&&
     (!candidate||c.priority<candidate->priority))candidate=&c;
  if(candidate){output(*candidate,true);candidate->shed=false;}
}
String boolean(bool v){return v?"true":"false";}
String json(){
  String s="{\"firmware\":\"1.1-3load\",\"uptime_ms\":"+String(millis());
  s+=",\"mode\":\""+String(automatic?"AUTO":"MANUAL")+"\",\"power_budget_w\":"+String(budget,3);
  s+=",\"sensor_fault\":"+boolean(!allOnline)+",\"total_power_w\":"+(allOnline?String(total,3):String("null"));
  s+=",\"load_shedding_events\":"+String(events)+",\"sensors\":[";
  for(int i=0;i<3;i++){
    Channel &c=channels[i];if(i)s+=",";
    s+="{\"address\":\"0x"+String(c.address,HEX)+"\",\"name\":\""+String(c.name)+"\"";
    s+=",\"online\":"+boolean(c.online)+",\"enabled\":"+boolean(c.enabled);
    s+=",\"locked\":"+boolean(c.locked)+",\"shed\":"+boolean(c.shed)+",\"priority\":"+String(c.priority);
    s+=",\"fault\":\""+String(c.fault)+"\",\"max_current_a\":"+String(c.limit,3);
    s+=",\"voltage_v\":"+(c.online?String(c.voltage,3):String("null"));
    s+=",\"current_a\":"+(c.online?String(c.current,4):String("null"));
    s+=",\"power_w\":"+(c.online?String(c.power,3):String("null"));
    s+=",\"energy_wh\":"+String(c.wh,6)+",\"peak_power_w\":"+String(c.peak,3)+"}";
  }
  return s+"]}";
}
bool number(String s,float &v){
  s.trim();char* end;v=strtof(s.c_str(),&end);
  return end!=s.c_str()&&*end=='\0'&&isfinite(v);
}
void command(String line){
  line.trim();line.toUpperCase();
  if(line=="STOP"){stopAll();Serial.println("All outputs OFF");return;}
  if(line=="READ"||line=="JSON"||line=="STATUS"){Serial.println(json());return;}
  if(line=="SCAN"){sample();Serial.println(json());return;}
  if(line=="AUTO"){sample();automatic=allOnline;Serial.println(automatic?"AUTO enabled; only requested loads eligible":"Sensor fault");return;}
  if(line=="MANUAL"){automatic=false;over=false;for(auto &c:channels)c.shed=false;Serial.println("MANUAL");return;}
  if(line.startsWith("BUDGET ")){float v;if(number(line.substring(7),v)&&v>=0.10f&&v<=10.0f){budget=v;over=false;Serial.println("OK");return;}}
  if(line.startsWith("RATE ")){float v;if(number(line.substring(5),v)&&v>=0&&v<=10){rate=v;Serial.println("OK");return;}}
  // LOAD n ON/OFF, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3,
  // CURRENT n amps, EXPECT n watts (measured increment including startup margin).
  int first=line.indexOf(' '),second=line.indexOf(' ',first+1);
  if(first>0){
    String op=line.substring(0,first),idText=second<0?line.substring(first+1):line.substring(first+1,second);
    if(idText=="1"||idText=="2"||idText=="3"){
      Channel &c=channels[idText.toInt()-1];String arg=second<0?"":line.substring(second+1);
      float value;
      if(op=="LOAD"&&arg=="OFF"){output(c,false);c.wanted=false;c.shed=false;Serial.println("OK");return;}
      if(op=="LOAD"&&arg=="ON"){sample();if(canEnable(c)){
        c.wanted=true;c.shed=false;output(c,true);Serial.println("OK");return;}}
      if(op=="CLEAR"&&arg==""){sample();if(allOnline&&c.online&&!c.enabled&&fabsf(c.current)<=c.limit){c.fault="";Serial.println("OK; load remains OFF");return;}}
      if(op=="LOCK"&&(arg=="ON"||arg=="OFF")){c.locked=arg=="ON";Serial.println("OK");return;}
      if(op=="PRIORITY"&&(arg=="1"||arg=="2"||arg=="3")){c.priority=arg.toInt();Serial.println("OK");return;}
      if(op=="CURRENT"&&number(arg,value)&&value>=0.01f&&value<=HARD_MAX_A){c.limit=value;if(c.online&&fabsf(c.current)>c.limit)trip(c,"overcurrent");Serial.println("OK");return;}
      if(op=="EXPECT"&&number(arg,value)&&value>0&&value<=10){c.expected=value;Serial.println("OK");return;}
    }
  }
  Serial.println("Rejected. Commands: READ, SCAN, LOAD n ON/OFF, CLEAR n, LOCK n ON/OFF, PRIORITY n 1..3, CURRENT n A, EXPECT n W, BUDGET W, AUTO, MANUAL, STOP");
}
void setup(){
  for(auto &c:channels){digitalWrite(c.pin,LOW);pinMode(c.pin,OUTPUT);digitalWrite(c.pin,LOW);}
  Serial.begin(115200);Wire.begin(SDA_PIN,SCL_PIN,100000);Wire.setTimeOut(50);sample();
  if(strlen(WIFI_SSID)){
    WiFi.mode(WIFI_STA);WiFi.begin(WIFI_SSID,WIFI_PASSWORD);wifiAt=millis();
    server.on("/api/telemetry",HTTP_GET,[](){server.sendHeader("Cache-Control","no-store");server.send(200,"application/json",json());});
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
  if(strlen(WIFI_SSID)){
    if(WiFi.status()==WL_CONNECTED){if(!serverStarted){server.begin();serverStarted=true;Serial.print("http://");Serial.print(WiFi.localIP());Serial.println("/api/telemetry");}server.handleClient();}
    else{if(serverStarted){server.stop();serverStarted=false;}if(millis()-wifiAt>=15000){wifiAt=millis();WiFi.reconnect();}}
  }
  delay(2);
}
