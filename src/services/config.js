// Shared validation for dashboard and local SQLite API.
export const SOURCES = ['simulation', 'hardware'];
export const CURRENT_LIMITS = [0.01, 0.02, 0.025, 0.05, 0.1, 0.15, 0.2, 0.25, 0.5, 1, 2, 3, 4, 5];
export function defaultConfig(source='simulation') {
  return { limitWatts:source==='hardware'?0.70:35, tariff:0.15, socketUrl:source==='hardware'?'http://192.168.4.1/api/telemetry':'ws://192.168.1.50/ws',
    loads:[1,2,3].map(id=>({id,name:source==='hardware'?['Cooling Fan','LED 1','LED 2'][id-1]:'Load '+id,
      priority:id,ratedWatts:source==='hardware'?0:[9.6,14.4,6][id-1],
      profileAuto:source==='hardware',maxCurrent:5,maxPower:0,minVoltage:0,maxVoltage:0,locked:false,hoursPerDay:1})) };
}
const bounded = (n,min,max)=>typeof n==='number'&&Number.isFinite(n)&&n>=min&&n<=max;
export function validateConfig(c,source='simulation') {
  if(!c||!bounded(c.limitWatts,0.1,source==='hardware'?10:1000)||!bounded(c.tariff,0,10)||
     typeof c.socketUrl!=='string'||c.socketUrl.length>300||
     !Array.isArray(c.loads)||c.loads.length!==3) return false;
  try {const u=new URL(c.socketUrl);if(!['ws:','wss:','http:'].includes(u.protocol)||u.username||u.password)return false;} catch{return false;}
  const ids=new Set(c.loads.map(l=>l?.id));
  return new Set(c.loads.map(l=>l?.priority)).size===3 && ids.size===3 && [1,2,3].every(id=>ids.has(id)) && c.loads.every(l=>
    typeof l.name==='string'&&l.name.trim().length>0&&l.name.length<=60 &&
    Number.isInteger(l.priority)&&l.priority>=1&&l.priority<=3 &&
    bounded(l.ratedWatts,0,source==='hardware'?10:1000)&&(source==='hardware'?bounded(l.maxCurrent,.01,5):CURRENT_LIMITS.includes(l.maxCurrent))&&
    bounded(l.maxPower??0,0,2)&&bounded(l.minVoltage??0,0,6)&&bounded(l.maxVoltage??0,0,6)&&(!(l.minVoltage&&l.maxVoltage)||l.minVoltage<=l.maxVoltage)&&
    (l.profileAuto===undefined||typeof l.profileAuto==='boolean')&&typeof l.locked==='boolean'&&bounded(l.hoursPerDay,0,24));
}
export const formatEnergy = wh => (wh/1000).toFixed(6);
