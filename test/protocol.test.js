import test from 'node:test';
import assert from 'node:assert/strict';
import { normalizeTelemetry, sumPower } from '../src/services/protocol.js';
import { defaultConfig, validateConfig } from '../src/services/config.js';
import { generateSimulation } from '../src/services/simulation.js';
const packet=()=>({firmware:'1.0',mode:'MANUAL',fan_on:true,power_budget_w:0.7,
  sensors:['0x40','0x41','0x44'].map(address=>({address,online:true,voltage_v:5,current_a:0.04,power_w:0.2}))});
test('legacy firmware only reports actual switch state for channel 1',()=>{
  const p=normalizeTelemetry(packet());
  assert.deepEqual(p.loads.map(l=>l.enabled),[true,null,null]);
  assert.ok(Math.abs(sumPower(p.loads)-0.6)<1e-9);
});
test('offline sensor stays null, not fictitious zero',()=>{
  const p=packet();Object.assign(p.sensors[1],{online:false,voltage_v:null,current_a:null,power_w:null});
  const n=normalizeTelemetry(p);assert.equal(n.onlineCount,2);assert.equal(n.loads[1].watts,null);
});
test('three independent switch states and priorities',()=>{
  const p=packet();p.sensors.forEach((s,i)=>Object.assign(s,{enabled:i!==1,priority:3-i,locked:i===0}));
  const n=normalizeTelemetry(p);assert.deepEqual(n.loads.map(l=>l.enabled),[true,false,true]);assert.equal(n.loads[0].locked,true);
});
test('invalid telemetry rejected',()=>{const p=packet();p.sensors[1].address='0x40';assert.equal(normalizeTelemetry(p),null);});
test('hardware config valid',()=>assert.ok(validateConfig(defaultConfig('hardware'))));
test('overcurrent overrides lock',()=>{
  const l={id:1,name:'Test',priority:1,voltage:5,current:0,watts:0,enabled:true,locked:true,ratedWatts:10,maxCurrent:.25};
  assert.equal(generateSimulation([l],20).loads[0].enabled,false);
});
