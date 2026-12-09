// Proposed protocol v1. Agree this format with the embedded team before flashing firmware.
export const initialLoads = [
  { id: 1, name: 'Load 1', priority: 1, enabled: true, voltage: 12, current: 0.8, watts: 9.6 },
  { id: 2, name: 'Load 2', priority: 2, enabled: true, voltage: 12, current: 1.2, watts: 14.4 },
  { id: 3, name: 'Load 3', priority: 3, enabled: true, voltage: 12, current: 0.5, watts: 6.0 },
];
export const sumPower = loads => loads.reduce((sum, load) => sum + (load.online===false ? 0 : (load.watts ?? 0)), 0);
export function normalizeTelemetry(payload) {
  if (payload && Array.isArray(payload.sensors)) {
    const addresses=['0x40','0x41','0x44'];
    if(payload.sensors.length!==3||!Number.isFinite(payload.power_budget_w)||payload.power_budget_w<=0)return null;
    const loads=addresses.map((address,i)=>{
      const s=payload.sensors.find(x=>x?.address?.toLowerCase()===address);
      if(!s||typeof s.online!=='boolean')return null;
      if(s.online && (![s.voltage_v,s.current_a,s.power_w].every(Number.isFinite)||s.voltage_v<0||s.power_w<0))return null;
      return {id:i+1,name:s.name||'Channel '+(i+1),address,online:s.online,
        enabled:typeof s.enabled==='boolean'?s.enabled:i===0&&typeof payload.fan_on==='boolean'?payload.fan_on:null,
        basePriority:Number.isInteger(s.base_priority)?s.base_priority:null,schedule:s.schedule??null,restoreEstimate:Number.isFinite(s.restore_estimate_w)?s.restore_estimate_w:null,priority:Number.isInteger(s.priority)?s.priority:i+1,locked:s.locked===true,
        fault:s.fault||null,shed:s.shed===true,controlled:typeof s.enabled==='boolean'||i===0,
        voltage:s.online?s.voltage_v:null,current:s.online?s.current_a:null,watts:s.online?s.power_w:null,
        energyWh:s.energy_wh??null,maxCurrent:s.max_current_a??null,benchCurrent:s.bench_current_ceiling_a??null,effectiveCurrent:s.effective_current_limit_a??null,gpio:s.gpio??null,expectedWatts:s.expected_w??null,manualRestart:typeof s.manual_restart_required==='boolean'?s.manual_restart_required:null,profileAuto:typeof s.profile_auto==='boolean'?s.profile_auto:null,profileValid:s.profile_valid===true,profileKind:typeof s.profile_kind==='string'?s.profile_kind:null,profileStatus:typeof s.profile_status==='string'?s.profile_status:null,profileVoltage:Number.isFinite(s.profile_voltage_v)?s.profile_voltage_v:null,profileCurrent:Number.isFinite(s.profile_current_a)?s.profile_current_a:null,profilePower:Number.isFinite(s.profile_power_w)?s.profile_power_w:null,disconnected:s.load_disconnected===true,requested:typeof s.requested==='boolean'?s.requested:s.enabled===true||s.shed===true,maxPower:s.max_power_w??null,minVoltage:s.min_voltage_v??null,maxVoltage:s.max_voltage_v??null,voltageWarning:s.voltage_warning===true,offCurrentWarning:s.off_current_warning===true,faultCurrent:s.fault_current_a??null,faultVoltage:s.fault_voltage_v??null,faultPower:s.fault_power_w??null};
    });
    if(loads.some(x=>!x))return null;
    return {loads,clockValid:payload.clock_valid===true,clockEpoch:payload.clock_epoch??null,clockLocalMinute:Number.isInteger(payload.clock_local_minute)?payload.clock_local_minute:null,storageFault:payload.storage_fault===true,priorityWindow:payload.priority_window??null,limit:payload.power_budget_w,mode:payload.mode,firmware:payload.firmware,
      onlineCount:loads.filter(l=>l.online).length,sensorFault:loads.some(l=>!l.online)||payload.sensor_fault===true,
      budgetState:payload.budget_state??null,nextShedChannel:payload.next_shed_channel??null,overloadRemaining:Number.isFinite(payload.overload_remaining_ms)?payload.overload_remaining_ms:null,supplyReady:typeof payload.supply_ready==='boolean'?payload.supply_ready:null,supplyState:payload.supply_state??null,recoveryPending:payload.auto_recovery_pending===true,restartReason:payload.restart_reason??null,powerInterruptions:payload.power_interruptions??null,uptime:payload.uptime_ms,sheddingEvents:payload.load_shedding_events,controlEnabled:payload.control_enabled===true};
  }
  if (!payload || payload.type !== 'telemetry' || !Array.isArray(payload.loads) || payload.loads.length !== 3) return null;
  const ids = new Set();
  const loads = payload.loads.map((input) => {
    if (!input || !Number.isInteger(input.id) || input.id < 1 || input.id > 3 || ids.has(input.id)) return null;
    ids.add(input.id);
    if (typeof input.enabled !== 'boolean' || !Number.isInteger(input.priority) || input.priority < 1 || input.priority > 3) return null;
    if (![input.voltage, input.current, input.watts].every(n => typeof n === 'number' && Number.isFinite(n) && n >= 0)) return null;
    return { id: input.id, name: `Load ${input.id}`, enabled: input.enabled, priority: input.priority, voltage: input.voltage, current: input.current, watts: input.enabled ? input.watts : 0 };
  });
  if (loads.some(item => item === null) || ids.size !== 3 || typeof payload.limitWatts !== 'number' || !Number.isFinite(payload.limitWatts) || payload.limitWatts <= 0) return null;
  return { loads: loads.sort((a,b) => a.id - b.id), limit: payload.limitWatts };
}
