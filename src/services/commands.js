// Keep network commands intentionally restricted to explicit controller operations.
export function validControllerCommand(value){
  if(typeof value!=='string'||value.length>80||value.trim()!==value||/[\r\n]/.test(value))return false;
  if(/^PRIORITIES [123] [123] [123]$/.test(value))return new Set(value.split(' ').slice(1)).size===3;
  if(/^(AUTO|MANUAL|STOP)$/.test(value)||/^PROFILE [123] (AUTO|MANUAL)$/.test(value))return true;
  if(/^(LOAD|LOCK) [123] (ON|OFF)$/.test(value)||/^CLEAR [123]$/.test(value)||/^PRIORITY [123] [123]$/.test(value))return true;
  const m=value.match(/^(?:(CURRENT|EXPECT|POWER|VMIN|VMAX) [123]|(BUDGETAUTO|BUDGET|RATE)) (\d+(?:\.\d+)?)$/);
  if(!m)return false;
  const n=Number(m[3]),op=m[1]||m[2];
  return Number.isFinite(n)&&(op==='CURRENT'?n>=.01&&n<=5:(op==='BUDGET'||op==='BUDGETAUTO')?n>=.1&&n<=10:op==='POWER'?n>=0&&n<=2:op==='VMIN'||op==='VMAX'?n>=0&&n<=6:n>=0&&n<=10);
}
