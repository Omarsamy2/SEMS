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

import { validControllerCommand } from '../src/services/commands.js';
test('control command allowlist and bench limit',()=>{
  for(const c of ['LOAD 1 ON','LOAD 3 OFF','LOCK 2 ON','PRIORITY 3 1','CURRENT 1 0.25','EXPECT 2 0','BUDGET 0.7','STOP','AUTO','MANUAL','CLEAR 2'])assert.equal(validControllerCommand(c),true,c);
  for(const c of ['LOAD 4 ON','CURRENT 1 5.01','LOAD 1 ON\nSTOP','BUDGET 0','RATE NaN','TEST 1','LOAD 1 ON '])assert.equal(validControllerCommand(c),false,c);
});
test('new telemetry carries GPIO, control and disconnection advisory',()=>{
  const p=packet();p.control_enabled=true;p.sensors.forEach((s,i)=>Object.assign(s,{gpio:4+i,load_disconnected:i===1}));
  const n=normalizeTelemetry(p);assert.equal(n.controlEnabled,true);assert.deepEqual(n.loads.map(l=>l.gpio),[4,5,6]);assert.equal(n.loads[1].disconnected,true);
});
test('5 A is a selectable configured maximum',()=>{const c=defaultConfig('hardware');assert.ok(c.loads.every(l=>l.maxCurrent===5));assert.equal(validateConfig(c,'hardware'),true);c.loads[0].maxCurrent=5.01;assert.equal(validateConfig(c,'hardware'),false);assert.equal(validControllerCommand('CURRENT 2 5'),true);});

test('v0.7 diagnostics and threshold commands',()=>{
  for(const c of ['POWER 2 0.1','POWER 3 0','VMIN 2 4.5','VMAX 3 5.5','CURRENT 2 0.025'])assert.equal(validControllerCommand(c),true,c);
  for(const c of ['POWER 2 3','VMAX 1 7','CURRENT 3 0.001'])assert.equal(validControllerCommand(c),false,c);
  const p=packet();Object.assign(p.sensors[1],{enabled:false,fault:'overcurrent',fault_current_a:0.26,fault_voltage_v:5.3,fault_power_w:1.38,max_power_w:.1,requested:false,voltage_warning:true});
  const l=normalizeTelemetry(p).loads[1];assert.equal(l.fault,'overcurrent');assert.equal(l.faultCurrent,.26);assert.equal(l.maxPower,.1);assert.equal(l.voltageWarning,true);assert.equal(l.requested,false);
});

test('prototype trip ceiling remains separate from configured limit',()=>{const p=packet();Object.assign(p.sensors[1],{max_current_a:5,bench_current_ceiling_a:.25,effective_current_limit_a:.25,fault:'bench_overcurrent'});const l=normalizeTelemetry(p).loads[1];assert.equal(l.maxCurrent,5);assert.equal(l.benchCurrent,.25);assert.equal(l.effectiveCurrent,.25);assert.equal(l.fault,'bench_overcurrent');});

test('profile mode commands are bounded to three channels',()=>{
  for(const c of ['PROFILE 1 AUTO','PROFILE 2 MANUAL','PROFILE 3 AUTO'])assert.equal(validControllerCommand(c),true);
  for(const c of ['PROFILE 4 AUTO','PROFILE 2 ON','PROFILE 1 AUTO\nSTOP'])assert.equal(validControllerCommand(c),false);
});
test('learned profile is distinct from configured protection and model identity',()=>{
  const p=packet();Object.assign(p.sensors[1],{profile_auto:true,profile_valid:true,profile_kind:'aml7361_like',profile_status:'learned',profile_voltage_v:5,profile_current_a:.06,profile_power_w:.30,expected_w:.36,max_current_a:5,bench_current_ceiling_a:.25});
  const l=normalizeTelemetry(p).loads[1];assert.equal(l.profileAuto,true);assert.equal(l.profileKind,'aml7361_like');assert.equal(l.profilePower,.30);assert.equal(l.expectedWatts,.36);assert.equal(l.maxCurrent,5);assert.equal(l.benchCurrent,.25);
  assert.equal(normalizeTelemetry(packet()).loads[0].profileAuto,null);
});

test('power interlock telemetry and manual restart are distinct from faults and shedding',()=>{
  const p=packet();Object.assign(p,{firmware:'0.10-3load',supply_ready:false,supply_state:'voltage_out_of_range',restart_reason:'supply_out_of_range',power_interruptions:1});
  p.sensors.forEach(s=>Object.assign(s,{enabled:false,requested:false,shed:false,manual_restart_required:true}));
  const n=normalizeTelemetry(p);assert.equal(n.supplyReady,false);assert.equal(n.supplyState,'voltage_out_of_range');assert.equal(n.powerInterruptions,1);assert.ok(n.loads.every(l=>l.manualRestart&&!l.enabled&&!l.requested&&!l.shed));
  p.supply_ready=true;p.supply_state='ready';assert.ok(normalizeTelemetry(p).loads.every(l=>l.manualRestart&&!l.enabled));
  assert.equal(normalizeTelemetry(packet()).supplyReady,null);
});

test('atomic automatic budget command uses existing watt bounds',()=>{
 for(const c of ['BUDGETAUTO 0.4','BUDGETAUTO 0.7','BUDGETAUTO 10'])assert.equal(validControllerCommand(c),true,c);
 for(const c of ['BUDGETAUTO 0','BUDGETAUTO 0.09','BUDGETAUTO 10.01','BUDGETAUTO 1\\nLOAD 1 ON'])assert.equal(validControllerCommand(c),false,c);
});
test('budget shedding countdown is carried to the dashboard',()=>{const p=packet();Object.assign(p,{budget_state:'over_budget',next_shed_channel:3,overload_remaining_ms:1800});const n=normalizeTelemetry(p);assert.equal(n.nextShedChannel,3);assert.equal(n.overloadRemaining,1800);});

import { normalizePriorities,swapPriority,priorityCommand } from '../src/services/priorities.js';
test('priority selection swaps occupied ranks without changing channel properties',()=>{
 const loads=defaultConfig('hardware').loads;
 const swapped=swapPriority(loads,1,2);assert.deepEqual(swapped.map(l=>l.priority),[2,1,3]);assert.equal(swapped[0].maxCurrent,loads[0].maxCurrent);
 assert.deepEqual(swapPriority(swapped,3,1).map(l=>l.priority),[2,3,1]);assert.equal(priorityCommand(swapped),'PRIORITIES 2 1 3');
});
test('legacy duplicate ranks normalized, new duplicates rejected',()=>{
 const c=defaultConfig('hardware');c.loads[1].priority=1;assert.equal(validateConfig(c,'hardware'),false);c.loads=normalizePriorities(c.loads);assert.equal(validateConfig(c,'hardware'),true);
});
test('atomic priority command rejects duplicate or out-of-range ranks',()=>{
 for(const c of ['PRIORITIES 2 1 3','PRIORITIES 3 2 1'])assert.equal(validControllerCommand(c),true);
 for(const c of ['PRIORITIES 1 1 3','PRIORITIES 4 2 1','PRIORITIES 1 2 3\nLOAD 1 ON'])assert.equal(validControllerCommand(c),false);
});

import { samePriorityOrder } from '../src/services/priorities.js';
test('saved and live priorities compare by channel, not array order',()=>{
 const a=defaultConfig('hardware').loads;assert.equal(samePriorityOrder(a,[...a].reverse()),true);
 assert.equal(samePriorityOrder(a,swapPriority(a,1,2)),false);
 assert.equal(samePriorityOrder(a,a.slice(0,2)),false);
});

test('clock and daily schedule command validation',()=>{
 assert.equal(validControllerCommand('CLOCK 1800000000'),true);
 assert.equal(validControllerCommand('CLOCK 1000000000'),false);
 assert.equal(validControllerCommand('SCHEDULE 1 1 1320 360'),true);
 assert.equal(validControllerCommand('SCHEDULE 1 1 480 480'),false);
 assert.equal(validControllerCommand('SCHEDULE 4 1 480 600'),false);
 assert.equal(validControllerCommand('RANKWINDOW 1 480 1080 3 1 2'),true);
 assert.equal(validControllerCommand('RANKWINDOW 1 480 1080 1 1 2'),false);
});

test('explicit inspected-fault recovery command is scoped to one channel',()=>{assert.equal(validControllerCommand('REARM 1'),true);assert.equal(validControllerCommand('REARM 4'),false);});

test('daily schedule telemetry reports the actual switching state and restore estimate',()=>{const p=packet();p.sensors[0].schedule={enabled:true,start:720,end:780,status:'scheduled_off'};p.sensors[0].restore_estimate_w=.32;const n=normalizeTelemetry(p);assert.equal(n.loads[0].schedule.status,'scheduled_off');assert.equal(n.loads[0].restoreEstimate,.32);});

test('ESP32 local schedule minute is retained for OFF-boundary verification',()=>{const p=packet();p.clock_local_minute=760;p.clock_epoch=1800000000;p.clock_valid=true;assert.equal(normalizeTelemetry(p).clockLocalMinute,760);});
