import { useCallback, useEffect, useRef, useState } from 'react';
import { defaultConfig, validateConfig, CURRENT_LIMITS } from './services/config.js';
import { getConfig, saveConfig, getEnergy } from './services/database.js';
import PowerChart from './components/PowerChart.jsx';
import { normalizePriorities, swapPriority, priorityCommand, samePriorityOrder } from './services/priorities.js';
import { baseLoads, generateSimulation } from './services/simulation.js';
import { normalizeTelemetry, sumPower } from './services/protocol.js';
import { getEvents, getReadings, postEvent, postReadings } from './services/database.js';
const PAGES = ['Overview', 'Loads', 'History', 'Events', 'Schedule', 'Settings'];
const shortTime = time => new Date(time).toLocaleTimeString();
function LoadCard({ load, limit, onToggle, onClear, onCommand, canControl, hardware, advanced, stale, supplyReady=null, wh=0, tariff=0 }) {
  const faultNames={overcurrent:'Overcurrent — configured current limit exceeded',bench_overcurrent:'Bench protection — prototype current ceiling exceeded',sensor_offline:'INA260 communication failure',power_limit:'Individual power limit exceeded'};
  const requested=load.enabled===true||load.requested===true||load.shed===true;
  return <article className="panel load"><div className="between"><h3>{load.name}</h3><span className={`tag ${load.enabled?'on':'off'}`}>{stale?'STALE':load.online===false?'SENSOR FAULT':load.fault?'TRIPPED':load.shed?'SHED':load.enabled===null?'MONITOR ONLY':load.enabled?'ON':'OFF'}</span></div><p className="muted">Priority {load.priority} · {(stale||load.voltage==null?'—':load.voltage.toFixed(3))} V · {(stale||load.current==null?'—':load.current.toFixed(4))} A</p><div className="load-watts">{stale||load.watts==null?'—':load.watts.toFixed(3)} <small>W</small></div><div className="meter"><div style={{width:`${Math.min(100, (load.watts??0)/Math.max(limit,0.001)*100)}%`}}/></div><p className="muted">{load.gpio!=null?'GPIO '+load.gpio+' · ':''}{load.locked?'Locked · ':''}{hardware&&load.profileAuto===true?'Learned '+(load.profileValid?load.profilePower?.toFixed(3)+' W':'—'):('Rated '+(load.ratedWatts??0)+' W')} · Configured limit {load.maxCurrent??5} A</p><p className="muted">Effective current-based power ceiling (not regulated): {stale||load.voltage==null?'—':(load.voltage*(load.effectiveCurrent??load.maxCurrent??5)).toFixed(3)} W</p><p className="muted">{(wh/1000).toFixed(6)} kWh · ${(wh/1000*tariff).toFixed(4)}</p>{!stale&&load.fault&&<p role="alert"><strong>{faultNames[load.fault]||load.fault}</strong> · Safety trip (not priority shedding){load.requested&&<> · Requested; correct a configuration trip or confirm inspection in Settings to queue recovery.</>}{load.faultCurrent!=null&&<> · Trip reading: {load.faultCurrent.toFixed(4)} A, {load.faultVoltage?.toFixed(3)} V, {load.faultPower?.toFixed(3)} W</>}</p>}{!stale&&load.shed&&!load.fault&&<p role="status">{load.schedule?.status==='scheduled_off'?'Scheduled OFF — automatic start at the next ON window.':load.schedule?.status==='waiting_clock'?'Waiting for synchronized time.':'Waiting for available power — still requested; eligible for priority-based restoration.'}</p>}{!stale&&load.voltageWarning&&<p role="alert">Bus voltage outside configured warning range (advisory)</p>}{!stale&&load.offCurrentWarning&&<p role="alert">Current detected while commanded OFF — inspect wiring</p>}{!stale&&load.disconnected&&<p role="alert">Low-current advisory — check load; not a trip</p>}{hardware&&load.benchCurrent!=null&&<p className="muted">Prototype ceiling: {load.benchCurrent} A · Effective trip: {load.effectiveCurrent} A</p>}{!stale&&Math.abs(load.current)>(load.effectiveCurrent??load.maxCurrent??5)&&<p role="alert">Overcurrent warning</p>}<button className="outline" onClick={() => onToggle(load.id)} disabled={!canControl||(hardware&&!requested&&(!!load.fault||load.online===false||supplyReady===false))} title={!canControl?'Controller unavailable or live control not configured':''}>{requested?'Turn OFF / cancel request':'Request ON'}</button>{hardware&&!stale&&load.manualRestart===true&&<p className="muted">Manual restart required. {supplyReady===false?'Wait for a verified supply.':'Use Request ON to start this load.'}</p>}{hardware&&load.fault&&<button className="outline" disabled={!canControl||load.enabled||load.online===false} onClick={()=>onClear(load.id)}>Clear fault (keep OFF)</button>}{hardware&&<>{load.profileAuto!=null&&<div className="profile-info"><strong>{stale?'Auto matching unavailable':load.fault?'Auto matching paused — safety fault':!load.profileAuto?'Manual configuration':load.profileValid?'Auto matching complete'+(load.enabled?'':' (last measured)'):load.enabled?'Auto matching ongoing':'Auto matching waiting for load ON'}</strong>{!stale&&load.profileValid&&<p className="muted">Learned: {load.profileVoltage?.toFixed(2)} V · {load.profileCurrent?.toFixed(4)} A · {load.profilePower?.toFixed(3)} W. Restore estimate: {load.expectedWatts?.toFixed(3)} W.</p>}</div>}<p className="muted">Bus voltage is measured, not adjustable. {load.maxPower!=null&&<>Individual power trip: {load.maxPower===0?'disabled':load.maxPower+' W'}. </>}</p><label>Normal priority<select value={load.basePriority??load.priority} disabled={!canControl} onChange={e=>onCommand('PRIORITY '+load.id+' '+e.target.value)}>{[1,2,3].map(p=><option key={p} value={p}>{p} — {p===1?'Highest':p===2?'Medium':'Lowest'}</option>)}</select></label><label>Lock against shedding<input type="checkbox" checked={!!load.locked} disabled={!canControl} onChange={e=>onCommand('LOCK '+load.id+' '+(e.target.checked?'ON':'OFF'))}/></label></>}</article>;
}
export default function App() {
  const [config,setConfig]=useState(defaultConfig());
  const [draft,setDraft]=useState(defaultConfig());
  const [energy,setEnergy]=useState([]);
  const [controller,setController]=useState(null);
  const [commandBusy,setCommandBusy]=useState(false);
  const [commandStatus,setCommandStatus]=useState('');
  const commandLock=useRef(false);
  const saveLock=useRef(false);
  const [saving,setSaving]=useState(false);
  const commandEpoch=useRef(0);
  const [clock,setClock]=useState(Date.now());
  const [scheduleDraft,setScheduleDraft]=useState(null);
  const configRef=useRef(config);
  const [page, setPage] = useState('Overview');
  const [mode, setMode] = useState('simulation');
  const [socketUrl, setSocketUrl] = useState('ws://192.168.1.50/ws');
  const [connection, setConnection] = useState('Simulation active');
  const [loads, setLoads] = useState(baseLoads);
  const [limit, setLimit] = useState(35);
  const [draftLimit, setDraftLimit] = useState('35');
  const [draftPriorities, setDraftPriorities] = useState({1:1,2:2,3:3});
  const [events, setEvents] = useState([]);
  const [storedReadings, setStoredReadings] = useState([]);
  const [dbStatus, setDbStatus] = useState('Checking storage…');
  const modeRef = useRef(mode);
  const [configReady,setConfigReady]=useState(false);
  useEffect(()=>{let alive=true;setConfigReady(false);setEnergy([]);
    getConfig(mode).then(saved=>{if(!alive)return;const c={...saved,loads:normalizePriorities(saved.loads)};configRef.current=c;setConfig(c);setDraft(c);setSocketUrl(c.socketUrl);setLimit(c.limitWatts);limitRef.current=c.limitWatts;setConfigReady(true);}).catch(()=>{if(alive){setDbStatus('Settings unavailable — start backend');}});
    return ()=>{alive=false};
  },[mode]);
  useEffect(()=>{const t=setInterval(()=>setClock(Date.now()),1000);return()=>clearInterval(t)},[]);
  useEffect(()=>{let alive=true;const poll=()=>getEnergy(mode).then(e=>{if(alive)setEnergy(e)}).catch(()=>{});poll();const t=setInterval(poll,2000);return()=>{alive=false;clearInterval(t)}},[mode]);
  useEffect(() => { modeRef.current = mode; }, [mode]);
  const refreshDatabase = useCallback(async () => {
    try {
      const [savedEvents, savedReadings] = await Promise.all([getEvents(), getReadings()]);
      setEvents(savedEvents); setStoredReadings(savedReadings); setDbStatus('SQLite connected');
    } catch { setDbStatus('Database offline — start npm run server'); }
  }, []);
  useEffect(() => { refreshDatabase(); }, [refreshDatabase]);
  useEffect(() => { if (page === 'Events' || page === 'History') refreshDatabase(); }, [page, refreshDatabase]);
  const [history, setHistory] = useState([]);
  const [lastSample, setLastSample] = useState(null);
  const loadsRef = useRef(loads); const limitRef = useRef(limit); const wsRef = useRef(null);
  useEffect(() => { loadsRef.current=loads; }, [loads]);
  useEffect(() => { limitRef.current=limit; }, [limit]);
  const log = useCallback((message, loadId = null) => {
    const item = {ts:Date.now(), message, source:modeRef.current, loadId};
    setEvents(prev => [item,...prev].slice(0,500));
    postEvent(item).then(() => setDbStatus('SQLite connected')).catch(() => setDbStatus('Database offline — event not saved'));
  }, []);
  const record = useCallback(newLoads => {
    const ts=Date.now(); setLoads(newLoads); loadsRef.current = newLoads;
    setHistory(prev=>[...prev,{ts, watts:newLoads.every(l=>l.online!==false)?sumPower(newLoads):null}].slice(-1000)); setLastSample(ts);
    postReadings({source:modeRef.current,loads:newLoads}).then(() => setDbStatus('SQLite connected')).catch(() => setDbStatus('Database offline — reading not saved'));
  },[]);
  useEffect(() => {
    if (mode !== 'simulation' || !configReady) return;
    setConnection('Simulation active');
    const sample = () => {
      const { loads: next, messages }=generateSimulation(loadsRef.current.map(l=>({...l,...configRef.current.loads.find(c=>c.id===l.id)})),limitRef.current);
      record(next); messages.forEach(message=>log(message));
    };
    sample(); const timer=setInterval(sample,2000); return () => clearInterval(timer);
  },[mode,record,log,configReady]);
  useEffect(() => {
    if (mode !== 'hardware' || !configReady) return;
    let disposed=false, timer, previous=null;
    setConnection('Connecting…');setLastSample(null);setController(null);
    const consume=data=>{
      const parsed=normalizeTelemetry(data);
      if(!parsed)throw new Error('Invalid controller telemetry');
      if(disposed)return;
      setConnection('ESP32 connected');setController(parsed);
      limitRef.current=parsed.limit;setLimit(parsed.limit);
      const next=parsed.loads.map(l=>({...l,name:configRef.current.loads.find(c=>c.id===l.id)?.name||l.name}));
      if(previous)for(const l of next){
        const old=previous.find(x=>x.id===l.id);
        if(old?.online!==l.online)log(l.online?'Sensor recovered':'Sensor disconnected',l.id);
        if(old?.enabled!==l.enabled&&l.enabled!==null)log(l.enabled?'Load enabled':'Load disabled',l.id);
        if(old?.fault!==l.fault&&l.fault)log('Safety trip: '+l.fault+(l.faultCurrent!=null?' at '+l.faultCurrent.toFixed(4)+' A':''),l.id);
        if(l.profileValid&&!old?.profileValid)log('Auto matching complete — '+l.profilePower+' W',l.id);
        if(old?.shed!==l.shed)log(l.shed?'Automatic budget shedding':'Load no longer shed',l.id);
        if(old?.disconnected!==l.disconnected)log(l.disconnected?'Possible load disconnection':'Low-current advisory cleared',l.id);
      }
      else {log('ESP32 telemetry connected');for(const l of next)if(l.online===false)log('Sensor offline',l.id);}
      previous=next;record(next);
    };
    if(socketUrl.startsWith('http:')){
      const poll=async()=>{
        const epoch=commandEpoch.current;
        try{
          const response=await fetch('/api/controller/telemetry',{signal:AbortSignal.timeout(3500)});
          if(!response.ok)throw new Error('Controller unavailable');
          const data=await response.json();
          if(!commandLock.current&&epoch===commandEpoch.current)consume(data);
        }catch{if(!disposed&&!commandLock.current&&epoch===commandEpoch.current)setConnection('ESP32 disconnected');}
        if(!disposed)timer=setTimeout(poll,1000);
      };
      poll();return()=>{disposed=true;clearTimeout(timer)};
    }
    let ws;
    try{ws=new WebSocket(socketUrl)}catch{setConnection('Invalid endpoint');return;}
    ws.onmessage=e=>{try{consume(JSON.parse(e.data))}catch{if(!disposed)setConnection('Invalid telemetry')}};
    ws.onerror=()=>{if(!disposed)setConnection('WebSocket error')};
    ws.onclose=()=>{if(!disposed)setConnection('Disconnected')};
    return()=>{disposed=true;ws.close()};
  },[mode,socketUrl,log,record,configReady]);
  const switchMode = next=>{
    if(next===mode||saveLock.current||commandLock.current)return;
    if(next==='simulation'){setLoads(baseLoads());loadsRef.current=baseLoads();setLimit(35);limitRef.current=35;setDraftLimit('35');setDraftPriorities({1:1,2:2,3:3});}
    setConfigReady(false);setEnergy([]);setHistory([]);setLastSample(null);setMode(next);log(`Switched to ${next} mode`);
  };
  const sendCommands=async(commands)=>{
    if(commandLock.current||mode!=='hardware'||stale||!controller?.controlEnabled)return false;
    commandLock.current=true;commandEpoch.current++;setCommandBusy(true);setCommandStatus('Sending command…');
    try{
      for(const command of commands){
        const reply=await fetch('/api/controller/command',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({command}),signal:AbortSignal.timeout(4000)});
        const result=await reply.json();
        if(!reply.ok||!result.ok){if(result.telemetry){const actual=normalizeTelemetry(result.telemetry);if(actual){setController(actual);setLoads(actual.loads);loadsRef.current=actual.loads;}}throw new Error(result.error||'Command rejected');}
        const parsed=normalizeTelemetry(result.telemetry);
        if(!parsed)throw new Error('Invalid command response');
        setController(parsed);setLimit(parsed.limit);limitRef.current=parsed.limit;setLoads(parsed.loads);loadsRef.current=parsed.loads;
        if(command.startsWith('CLOCK ')){
          const epoch=Number(command.split(' ')[1]);
          if(!parsed.clockValid||!Number.isFinite(parsed.clockEpoch)||Math.abs(parsed.clockEpoch-epoch)>5)throw new Error('ESP32 clock synchronization not confirmed');
          const fields=new Intl.DateTimeFormat('en-US',{timeZone:'America/Indiana/Indianapolis',hour:'2-digit',minute:'2-digit',hourCycle:'h23'}).formatToParts(new Date(parsed.clockEpoch*1000));
          const local=Number(fields.find(x=>x.type==='hour').value)*60+Number(fields.find(x=>x.type==='minute').value);
          if(parsed.clockLocalMinute!==local&&parsed.clockLocalMinute!==(local+1)%1440)throw new Error('ESP32 local time zone mismatch; schedule not confirmed');
        }
        if(command.startsWith('SCHEDULE ')){
          const [,id,en,start,end]=command.split(' ').map(Number),l=parsed.loads.find(x=>x.id===id),w=l?.schedule;
          if(!w||w.enabled!==Boolean(en)||w.start!==start||w.end!==end)throw new Error('Schedule acknowledgement mismatch for channel '+id);
          const m=parsed.clockLocalMinute,valid=Number.isInteger(m)&&m>=0&&m<1440;
          const inside=valid&&(start<end?m>=start&&m<end:m>=start||m<end);
          if(en&&!inside&&l.enabled!==false)throw new Error('Channel '+id+' did not switch OFF as scheduled');
          if(en&&!inside&&l.offCurrentWarning)throw new Error('Channel '+id+' GPIO is OFF but current remains; inspect MOSFET wiring');
        }
        if(command.startsWith('PRIORITIES ')&&!samePriorityOrder(parsed.loads.map(l=>({...l,priority:l.basePriority??l.priority})),command.split(' ').slice(1).map((p,i)=>({id:i+1,priority:Number(p)}))))throw new Error('Priority acknowledgement mismatch');
        if(/^PRIORIT(?:Y|IES) /.test(command)){
          setDraft(d=>({...d,loads:d.loads.map(l=>({...l,priority:parsed.loads.find(r=>r.id===l.id)?.basePriority??parsed.loads.find(r=>r.id===l.id)?.priority??l.priority}))}));
          log('Priority order updated: '+parsed.loads.slice().sort((a,b)=>a.priority-b.priority).map(l=>'Channel '+l.id).join(' → '));
        }
        log('Controller accepted: '+command);
      }
      setCommandStatus('Controller acknowledged; verify live telemetry.');return true;
    }catch(error){setCommandStatus(error.message+' — earlier commands may have applied; verify live state.');return false;}
    finally{commandEpoch.current++;commandLock.current=false;setCommandBusy(false);}
  };
  const toggleLoad = id => {
    if(mode==='hardware'){const l=loadsRef.current.find(x=>x.id===id);if(typeof l?.enabled==='boolean')void sendCommands(['LOAD '+id+' '+(l.enabled||l.requested||l.shed?'OFF':'ON')]);return;}
    const next=loadsRef.current.map(l=>l.id===id?{...l,enabled:!l.enabled,current:0,watts:0}:l);
    loadsRef.current=next;setLoads(next);log(`Load ${id} toggled from dashboard`);
    const updated=generateSimulation(next,limitRef.current);loadsRef.current=updated.loads;setLoads(updated.loads);updated.messages.forEach(log);
  };
  const save = async event => {
    event.preventDefault();
    if(saveLock.current||commandLock.current)return;
    if(!validateConfig(draft,mode)){window.alert('Check configuration values and telemetry URL.');return;}
    saveLock.current=true;setSaving(true);
    const previousUrl=configRef.current.socketUrl;
    try{
      const saved=await saveConfig(mode,draft);configRef.current=saved;setConfig(saved);setDraft(saved);setSocketUrl(saved.socketUrl);
      if(mode==='simulation'){setLimit(saved.limitWatts);limitRef.current=saved.limitWatts;setCommandStatus('Configuration saved.');}
      log('Dashboard configuration saved');
      if(mode==='hardware'){
        if(saved.socketUrl!==previousUrl||stale||!controller?.controlEnabled||!uniqueRanks){
          setCommandStatus('Configuration saved locally. Live settings not sent: reconnect to firmware v0.13 and save again.');return;
        }
        const commands=configurationCommands(saved);
        if(!commands.length){setCommandStatus('Configuration saved; live settings already match.');return;}
        const ok=await sendCommands(commands);
        if(ok){setCommandStatus('Configuration saved and applied to ESP32. Automatic recovery follows the live mode.');log('Saved settings synchronized with controller');}
        else setCommandStatus('Configuration saved locally; some live settings may not have applied. Verify telemetry and save again.');
      }
    }catch{window.alert('Settings not saved: database unavailable.');}
    finally{saveLock.current=false;setSaving(false);}
  };
  const editLoad=(id,key,value)=>setDraft(d=>({...d,loads:key==='priority'?swapPriority(d.loads,id,value):d.loads.map(l=>l.id===id?{...l,[key]:value}:l)}));
  const stale=mode==='hardware'&&(connection!=='ESP32 connected'||!lastSample||clock-lastSample>8000);
  const incomplete=mode==='hardware'&&loads.some(l=>l.online===false);
  const watts = sumPower(loads);
  const energyWh=energy.reduce((n,l)=>n+l.wh,0);
  const expectedDaily=config.loads.reduce((n,l)=>{const r=loads.find(x=>x.id===l.id);const w=mode==='hardware'&&r?.profileAuto===true?(r.profileValid?r.profilePower??0:0):l.ratedWatts;return n+w*l.hoursPerDay/1000;},0);
  const current=loads.reduce((n,l)=>n+(l.current??0),0);
  const displayedLoads=loads.map(l=>({...l,...config.loads.find(c=>c.id===l.id),priority:mode==='hardware'?l.priority:config.loads.find(c=>c.id===l.id).priority,locked:mode==='hardware'?l.locked:config.loads.find(c=>c.id===l.id).locked,maxCurrent:mode==='hardware'&&l.maxCurrent!=null?l.maxCurrent:config.loads.find(c=>c.id===l.id).maxCurrent,maxPower:mode==='hardware'?l.maxPower:null,minVoltage:mode==='hardware'?l.minVoltage:null,maxVoltage:mode==='hardware'?l.maxVoltage:null,profileAuto:mode==='hardware'?l.profileAuto:null}));
  const liveControl=mode==='hardware'&&!stale&&controller?.controlEnabled&&!commandBusy&&!saving;
  const budgetAuto=mode==='hardware'&&/^0\.(12|13)-/.test(controller?.firmware||'');
  const profiling=mode==='hardware'&&/^0\.(9|10|11|12|13)-/.test(controller?.firmware||'');
  const advanced=mode==='hardware'&&/^0\.(7|8|9|10|11|12|13)-/.test(controller?.firmware||'');
  const configurationCommands=(desired)=>{
    const live=loadsRef.current, commands=[];
    if(!samePriorityOrder(desired.loads,live.map(l=>({...l,priority:l.basePriority??l.priority}))))commands.push(priorityCommand(desired.loads));
    if(Math.abs(desired.limitWatts-limitRef.current)>.0005)commands.push('BUDGET '+desired.limitWatts);
    commands.push('RATE '+desired.tariff);
    for(const l of desired.loads){
      const r=live.find(x=>x.id===l.id);if(!r)continue;
      if(l.maxCurrent!==r.maxCurrent)commands.push('CURRENT '+l.id+' '+l.maxCurrent);
      if(advanced&&(l.maxPower??0)!==(r.maxPower??0))commands.push('POWER '+l.id+' '+(l.maxPower??0));
      if(l.locked!==r.locked)commands.push('LOCK '+l.id+' '+(l.locked?'ON':'OFF'));
      const auto=l.profileAuto??(l.ratedWatts===0);
      if(profiling&&auto){if(r.profileAuto!==true)commands.push('PROFILE '+l.id+' AUTO');}
      else if(r.profileAuto!==false||Math.abs(l.ratedWatts-(r.expectedWatts??0))>.0005)commands.push('EXPECT '+l.id+' '+l.ratedWatts);
      if(advanced&&((l.minVoltage??0)!==(r.minVoltage??0)||(l.maxVoltage??0)!==(r.maxVoltage??0)))commands.push('VMIN '+l.id+' 0','VMAX '+l.id+' '+(l.maxVoltage??0),'VMIN '+l.id+' '+(l.minVoltage??0));
    }
    return commands;
  };
  const applyBudgetAuto=()=>sendCommands(budgetAuto?['BUDGETAUTO '+draft.limitWatts]:['BUDGET '+draft.limitWatts,'AUTO']);
  const uniqueRanks=mode==='hardware'&&controller?.firmware?.startsWith('0.13-');
  const scheduling=mode==='hardware'&&controller?.firmware==='0.13-3load-r6';
  const scheduleLive=()=>({loads:[1,2,3].map(id=>({id,enabled:false,start:480,end:1080,...loadsRef.current.find(l=>l.id===id)?.schedule})),priority:{enabled:false,start:480,end:1080,ranks:[1,2,3],...controller?.priorityWindow}});
  const schedule=scheduleDraft??scheduleLive();
  const timeText=n=>String(Math.floor(n/60)).padStart(2,'0')+':'+String(n%60).padStart(2,'0');
  const minuteValue=v=>{const [h,m]=v.split(':').map(Number);return h*60+m;};
  const changeSchedule=(id,key,value)=>setScheduleDraft(old=>{const d=old??scheduleLive();return {...d,loads:d.loads.map(l=>l.id===id?{...l,...((key==='start'||key==='end')?{enabled:true}:{}),[key]:value}:l)};});
  const changeRankWindow=(key,value)=>setScheduleDraft(old=>{const d=old??scheduleLive();return {...d,priority:{...d.priority,[key]:value}};});
  const swapTimedRank=(i,v)=>{const r=[...schedule.priority.ranks],j=r.indexOf(v);[r[i],r[j]]=[r[j],r[i]];changeRankWindow('ranks',r);};
  const windowValid=w=>Number.isInteger(w.start)&&Number.isInteger(w.end)&&w.start>=0&&w.start<1440&&w.end>=0&&w.end<1440&&w.start!==w.end;
  const saveSchedule=async()=>{
    const live=scheduleLive(),commands=[];
    const active=schedule.loads.some(l=>l.enabled)||schedule.priority.enabled;
    if(active)commands.push('CLOCK '+Math.floor(Date.now()/1000));
    for(const l of schedule.loads){const r=live.loads.find(x=>x.id===l.id);if(l.enabled||l.enabled!==r.enabled||l.start!==r.start||l.end!==r.end)commands.push('SCHEDULE '+l.id+' '+Number(l.enabled)+' '+l.start+' '+l.end);}
    const p=schedule.priority;
    if(JSON.stringify(p)!==JSON.stringify(live.priority))commands.push('RANKWINDOW '+Number(p.enabled)+' '+p.start+' '+p.end+' '+p.ranks.join(' '));
    if(active&&(controller?.mode!=='AUTO'||schedule.loads.some(l=>l.enabled&&!loadsRef.current.find(r=>r.id===l.id)?.requested)))commands.push('AUTO');
    if(!commands.length){setScheduleDraft(null);return;}
    if(await sendCommands(commands))setScheduleDraft(null);
  };
  const clockSyncKey=useRef(null);
  useEffect(()=>{if(!scheduling){clockSyncKey.current=null;return;}
    if(!liveControl||Date.now()-(clockSyncKey.current??0)<10000)return;
    if(controller?.clockValid&&Math.abs(Date.now()/1000-(controller.clockEpoch??0))<=8)return;
    clockSyncKey.current=Date.now();void sendCommands(['CLOCK '+Math.floor(Date.now()/1000)]);
  },[scheduling,liveControl,controller?.clockValid,controller?.uptime]);
  const changeLiveSetting=c=>{
    if(c.startsWith('PRIORITY ')&&!uniqueRanks){setCommandStatus('Upload firmware v0.13 for automatic priority swaps.');return;}
    if(c.startsWith('PRIORITY ')){const [,id,rank]=c.split(' ');return sendCommands([priorityCommand(swapPriority(loadsRef.current.map(l=>({...l,priority:l.basePriority??l.priority})),Number(id),Number(rank)))]);}
    return sendCommands([c]);
  };
  const renderLoad=l=><LoadCard key={l.id} load={l} limit={limit} onToggle={toggleLoad} onClear={id=>sendCommands(['CLEAR '+id])} onCommand={changeLiveSetting} hardware={mode==='hardware'} advanced={advanced} canControl={(mode==='simulation'&&configReady)||(liveControl&&typeof l.enabled==='boolean')} stale={stale} supplyReady={controller?.supplyReady??null} wh={energy.find(e=>e.id===l.id)?.wh??0} tariff={config.tariff}/>;
  const previousStale=useRef(false);
  useEffect(()=>{if(mode==='hardware'&&stale&&!previousStale.current)log('Controller telemetry unavailable or stale');previousStale.current=stale},[mode,stale,log]);
  return <div className="shell"><aside className="sidebar"><div className="brand">SEMS</div><p className="project-name">ECE 49200 · Senior Design</p><nav aria-label="Pages">{PAGES.map(name=><button key={name} className={page===name?'selected':''} onClick={()=>setPage(name)}>{name}</button>)}</nav><div className="sidebar-bottom">Three-channel prototype<br/>Software v0.13-r6</div></aside><main className="main"><header className="top"><div><h1>{page}</h1><p className="muted">Smart Energy Management System</p></div><span className={`status ${mode==='hardware' && connection!=='ESP32 connected'?'warning':''}`}>● {connection}</span></header>{mode==='hardware'&&!stale&&controller?.supplyReady===false&&<p className="panel" role="alert"><strong>Power interlock — all loads OFF.</strong> {controller.supplyState==='stabilizing'?'Waiting for stable supply.':'Check unswitched 5 V bus at all INA260 sensors.'} {controller.recoveryPending?' Previously requested loads will recover automatically after stable voltage, subject to priority and safety limits.':' Manual ON required after recovery.'}</p>}{mode==='hardware'&&!stale&&controller?.supplyReady===true&&loads.some(l=>l.manualRestart===true)&&<p className="panel" role="status">Supply ready. Loads requiring restart will stay OFF until you select Request ON.</p>}{mode==='hardware'&&!stale&&controller&&<div className="panel section" role="status"><strong>Budget control: {controller.mode??'—'}</strong> · Live budget {controller.limit.toFixed(3)} W · Measured {incomplete?'—':watts.toFixed(3)+' W'}. {controller.supplyReady===false?'Supply interlock active.':controller.mode!=='AUTO'?'Automatic shedding is OFF. Enable AUTO on Loads or apply budget & enable AUTO in Settings.':controller.budgetState==='no_unlocked_load'||controller.budgetState==='locked_over_budget'?'No unlocked running load available to shed.':controller.nextShedChannel>0?'Next to shed: Channel '+controller.nextShedChannel+' · '+((controller.overloadRemaining??0)/1000).toFixed(1)+' s remaining.':controller.budgetState?.replaceAll('_',' ')??'Automatic shedding active.'}</div>}{mode==='hardware'&&commandStatus&&<p className="panel" role="status">{commandStatus}</p>}{mode==='hardware'&&controller&&!stale&&!samePriorityOrder(config.loads,loads.map(l=>({...l,priority:l.basePriority??l.priority})))&&<p className="footnote">Saved and live priority orders differ. Loads and Overview show confirmed ESP32 priorities. Save the desired order in Settings to synchronize.</p>}
   {page==='Overview'&&<>{mode==='hardware'&&<div className="panel section demo-controls"><div className="panel-title"><h2>Live demo controls</h2><span className="muted">5 V DC prototype</span></div><div className="demo-controls-row"><label>Power budget (W)<input aria-label="Live demo power budget" type="number" min="0.1" max="10" step="0.01" value={draft.limitWatts} onChange={e=>setDraft(d=>({...d,limitWatts:Number(e.target.value)}))}/></label><button className="primary" disabled={!liveControl||controller?.supplyReady===false||!Number.isFinite(draft.limitWatts)||draft.limitWatts<.1||draft.limitWatts>10} onClick={applyBudgetAuto}>Apply budget &amp; enable AUTO</button><button className="outline" disabled={!liveControl} onClick={()=>sendCommands(['MANUAL'])}>MANUAL</button><button className="outline stop-button" disabled={!liveControl} onClick={()=>sendCommands(['STOP'])}>STOP ALL</button></div><p className="muted">Priority order (lowest first): {displayedLoads.slice().sort((a,b)=>b.priority-a.priority||b.id-a.id).map(l=>l.name+(l.locked?' (locked)':'')).join(' → ')}</p><p className="footnote">Locks affect budget shedding only. Safety trips and supply interruptions always take precedence.</p></div>}<div className="metrics section"><div className="panel"><div className="muted">Total Power</div><div className="value">{stale||incomplete?'—':watts.toFixed(3)} <small>W</small></div></div><div className="panel"><div className="muted">Power Budget</div><div className="value">{limit.toFixed(3)} <small>W</small></div></div><div className="panel"><div className="muted">Active Loads</div><div className="value">{stale?'—':loads.filter(l=>l.enabled===true).length} <small>/ 3</small></div></div><div className="panel"><div className="muted">Recorded Energy</div><div className="value">{(energyWh/1000).toFixed(6)} <small>kWh</small></div></div></div><div className="metrics section"><div className="panel"><div className="muted">Total channel current</div><div className="value">{stale||incomplete?'—':current.toFixed(4)} <small>A</small></div></div><div className="panel"><div className="muted">Recorded energy cost</div><div className="value">${(energyWh/1000*config.tariff).toFixed(4)}</div></div><div className="panel"><div className="muted">Estimated daily usage</div><div className="value">{expectedDaily.toFixed(3)} <small>kWh</small></div></div><div className="panel"><div className="muted">Estimated daily cost</div><div className="value">${(expectedDaily*config.tariff).toFixed(2)}</div></div></div>{mode==='hardware'&&controller&&!stale&&<p className="muted">Firmware {controller.firmware||'legacy'} · {controller.mode||'—'} · {controller.onlineCount??3}/3 sensors online · {controller.sheddingEvents??0} shedding events</p>}{incomplete&&!stale&&<p role="alert" className="status warning section">Sensor fault: aggregate readings incomplete.</p>}{stale&&<p role="alert" className="status warning section">Controller disconnected or telemetry stale. Live readings unavailable.</p>}{!stale&&watts>limit&&<p role="alert" className="status warning section">Power budget exceeded — check locked loads and controller status.</p>}<div className="section-heading"><h2>Connected loads</h2><span className="muted">{mode==='simulation'?'Simulated readings':'ESP32 telemetry'}</span></div><div className="load-grid">{displayedLoads.map(renderLoad)}</div><div className="section"><PowerChart history={history} limit={limit} hardware={mode==='hardware'} stale={stale||incomplete}/></div></>}
   {page==='Loads'&&<><div className="section-heading"><h2>Load management</h2><span className="muted">1 = highest · 3 = lowest · selecting an occupied priority swaps ranks</span></div><div className="load-grid">{displayedLoads.map(renderLoad)}</div>{mode==='hardware'&&<div className="panel section"><h3>Controller commands</h3><p className="muted">Mode: {controller?.mode??'—'} · Budget: {limit.toFixed(3)} W · {controller?.budgetState?.replaceAll('_',' ')??'—'}</p><p className="footnote">AUTO sheds the lowest priority unlocked running load first. Fault protection overrides priorities and locks. MANUAL cancels pending budget restorations.</p><div className="toggle-group">{['AUTO','MANUAL','STOP'].map(c=><button className={controller?.mode===c?'chosen':''} key={c} disabled={!liveControl||(c==='AUTO'&&controller?.supplyReady===false)} onClick={()=>sendCommands([c])}>{c==='STOP'?'STOP ALL':c}</button>)}</div>{displayedLoads.filter(l=>l.fault).map(l=><button key={l.id} disabled={!liveControl} onClick={()=>sendCommands(['CLEAR '+l.id])}>Clear fault {l.id}</button>)}<p className="footnote">Commands require a matching local control token. STOP switches all loads off. CLEAR leaves the load off. Serial remains available.</p><p role="status">{commandStatus}</p></div>}</>}
   {page==='History'&&<><PowerChart history={history} limit={limit} hardware={mode==='hardware'} stale={stale||incomplete}/><div className="panel section"><div className="panel-title"><h2>Reading history</h2><span className="muted">Saved in SQLite · latest 100 readings shown</span></div><table><thead><tr><th>Time</th><th>Voltage (V)</th><th>Current (A)</th><th>Power (W)</th></tr></thead><tbody>{storedReadings.filter(r=>r.source===mode).slice(0,100).map(s=><tr key={s.id}><td>{new Date(s.ts).toLocaleString()} · Load {s.loadId}</td><td>{s.voltage.toFixed(2)}</td><td>{s.current.toFixed(3)}</td><td>{s.watts.toFixed(2)}</td></tr>)}</tbody></table></div></>}
   {page==='Schedule'&&<div className="settings-layout"><div className="panel"><h2>Real-time clock</h2><p className="muted">Indianapolis / Eastern Time · daily schedules · daylight saving follows controller time zone.</p><div className="value">{new Date(clock).toLocaleTimeString('en-US',{timeZone:'America/Indiana/Indianapolis'})}</div><p className="muted">Dashboard time · ESP32 last reported: {controller?.clockValid&&controller.clockEpoch?new Date(controller.clockEpoch*1000).toLocaleTimeString('en-US',{timeZone:'America/Indiana/Indianapolis'}):'—'}</p><p>ESP32 schedule minute: {Number.isInteger(controller?.clockLocalMinute)&&controller.clockLocalMinute>=0?timeText(controller.clockLocalMinute):'—'} (24-hour local time)</p><p>Controller clock: {controller?.clockValid?'Synchronized':'Waiting for time synchronization'} · OFF times enforced in every mode · ON scheduling: {controller?.mode==='AUTO'?'ACTIVE':'PAUSED (MANUAL)'}</p><p className="muted">Device schedules continue when the dashboard closes. After a full outage, scheduled loads wait for valid NTP or dashboard time.</p><button className="outline" disabled={!scheduling||!liveControl} onClick={()=>sendCommands(['CLOCK '+Math.floor(Date.now()/1000)])}>Synchronize ESP32 clock</button>{!scheduling&&<p role="status">Connect hardware with firmware v0.13-r6 to edit schedules.</p>}{controller?.storageFault&&<p role="alert">Flash storage error — automatic recovery inhibited.</p>}</div><div className="panel"><h2>Daily load schedules</h2><p className="footnote">Save and activate enables AUTO for configured schedules. Editing ON/OFF time enables that schedule. The OFF time is enforced in all modes, even for locked loads. The load is requested during its ON window. Faults, supply checks, power budget and minimum OFF cooldown still apply. Overnight intervals are supported.</p>{schedule.loads.map(l=><fieldset key={l.id}><legend>{config.loads.find(c=>c.id===l.id)?.name??'Channel '+l.id}</legend><p className="muted">Live: {loads.find(r=>r.id===l.id)?.enabled?'ON':'OFF'} · {(loads.find(r=>r.id===l.id)?.schedule?.status??'not reported').replaceAll('_',' ')}{loads.find(r=>r.id===l.id)?.restoreEstimate!=null?' · Restore estimate '+loads.find(r=>r.id===l.id).restoreEstimate.toFixed(3)+' W':''}</p><label>Enable daily schedule<input type="checkbox" checked={l.enabled} onChange={e=>changeSchedule(l.id,'enabled',e.target.checked)}/></label><label>ON time<input type="time" value={timeText(l.start)} onChange={e=>changeSchedule(l.id,'start',minuteValue(e.target.value))}/></label><label>OFF time<input type="time" value={timeText(l.end)} onChange={e=>changeSchedule(l.id,'end',minuteValue(e.target.value))}/></label></fieldset>)}<h2>Timed priority order</h2><p className="footnote">During this daily window, the selected ranks replace the normal Settings ranks. Outside it, the normal order resumes.</p><label>Enable timed priorities<input type="checkbox" checked={schedule.priority.enabled} onChange={e=>changeRankWindow('enabled',e.target.checked)}/></label><label>Start<input type="time" value={timeText(schedule.priority.start)} onChange={e=>changeRankWindow('start',minuteValue(e.target.value))}/></label><label>End<input type="time" value={timeText(schedule.priority.end)} onChange={e=>changeRankWindow('end',minuteValue(e.target.value))}/></label>{schedule.priority.ranks.map((rank,i)=><label key={i}>{config.loads.find(l=>l.id===i+1)?.name??'Channel '+(i+1)}<select value={rank} onChange={e=>swapTimedRank(i,Number(e.target.value))}>{[1,2,3].map(p=><option key={p} value={p}>{p} — {p===1?'Highest':p===2?'Medium':'Lowest'}</option>)}</select></label>)}<button className="primary" disabled={!scheduling||!liveControl||!schedule.loads.every(windowValid)||!windowValid(schedule.priority)} onClick={saveSchedule}>Save schedules &amp; activate AUTO</button><button className="outline" onClick={()=>setScheduleDraft(null)}>Reload live schedules</button><p role="status">{commandStatus}</p></div></div>}
   {page==='Events'&&<div className="panel"><div className="panel-title"><h2>System events</h2><span className="muted">{dbStatus} · persistent history</span></div><table><thead><tr><th>Time</th><th>Event</th></tr></thead><tbody>{events.map((e,i)=><tr key={e.id ?? `${e.ts}-${i}`}><td>{new Date(e.ts).toLocaleString()}</td><td>{e.loadId ? `Load ${e.loadId}: ` : ''}{e.message.replace(/^Learned load: (possible AML-7361|generic DC) — /,'Auto matching complete — ')}</td></tr>)}</tbody></table></div>}
   {page==='Settings'&&<div className="settings-layout"><div className="panel"><h2>Data source</h2><div className="toggle-group"><button className={mode==='simulation'?'chosen':''} onClick={()=>switchMode('simulation')}>Simulation</button><button className={mode==='hardware'?'chosen':''} onClick={()=>switchMode('hardware')}>ESP32 Wi-Fi</button></div><label>ESP32 telemetry URL<input type="url" value={draft.socketUrl} onChange={e=>setDraft(d=>({...d,socketUrl:e.target.value}))} placeholder="http://192.168.1.50/api/telemetry" disabled={mode!=='hardware'}/></label><p className="footnote">Enter the ESP32 private IPv4 HTTP telemetry URL printed in Serial Monitor. The local backend proxies requests. Legacy WebSocket remains supported.</p><p className="muted">Last sample: {lastSample?new Date(lastSample).toLocaleString():'None yet'}</p></div><form className="panel" onSubmit={save}><h2>Load configuration</h2>{scheduling&&displayedLoads.filter(l=>l.fault&&l.requested).map(l=><div key={l.id} className="panel"><strong>{l.name}: {l.fault}</strong><p className="footnote">Correct the setting and save first. For a remaining electrical fault, inspect the circuit and confirm it is safe before requesting recovery. A repeated trip stays OFF.</p><button type="button" className="outline" disabled={!liveControl||controller?.mode!=='AUTO'||controller?.supplyReady!==true} onClick={()=>{if(window.confirm('Confirm the circuit has been inspected, the fault corrected, and restarting this load is safe.'))void sendCommands(['REARM '+l.id]);}}>Confirm fault resolved &amp; resume</button></div>)}<h3>System power budget</h3><p className="footnote">Priority ranks are unique. Selecting a rank swaps the other channel. Save configuration applies live hardware settings without leaving AUTO mode.</p><label>Total power budget (W)<input type="number" min="0.1" max={mode==='hardware'?10:1000} step="0.01" value={draft.limitWatts} onChange={e=>setDraft(d=>({...d,limitWatts:Number(e.target.value)}))}/></label>{mode==='hardware'&&<><p className="muted">Live budget: {limit.toFixed(3)} W · {controller?.mode??'—'}. Apply budget only preserves the current mode.</p><button type="button" className="outline" disabled={!liveControl||!Number.isFinite(draft.limitWatts)||draft.limitWatts<0.1||draft.limitWatts>10} onClick={()=>sendCommands(['BUDGET '+draft.limitWatts])}>Apply power budget only</button> <button type="button" className="primary" disabled={!liveControl||controller?.supplyReady===false||!Number.isFinite(draft.limitWatts)||draft.limitWatts<0.1||draft.limitWatts>10} onClick={applyBudgetAuto}>Apply budget &amp; enable AUTO</button><p className="footnote">Use this button for automatic shedding tests. It never sends ON requests or changes channel protection.</p></>}<label>Electricity tariff ($/kWh)<input type="number" min="0" max="10" step="0.001" value={draft.tariff} onChange={e=>setDraft(d=>({...d,tariff:Number(e.target.value)}))}/></label>{draft.loads.map(l=><fieldset key={l.id}><legend>Channel {l.id}</legend><label>Appliance name<input maxLength="60" value={l.name} onChange={e=>editLoad(l.id,'name',e.target.value)}/></label>{mode==='hardware'&&profiling&&<label>Load configuration mode<select value={(l.profileAuto??(l.ratedWatts===0))?'AUTO':'MANUAL'} onChange={e=>editLoad(l.id,'profileAuto',e.target.value==='AUTO')}><option value="AUTO">Auto-detect / learn watts</option><option value="MANUAL">Manual expected watts</option></select></label>}<label>Rated / expected watts<input disabled={profiling&&(l.profileAuto??(l.ratedWatts===0))} type="number" min="0" step="0.001" max={mode==='hardware'?10:1000} value={l.ratedWatts} onChange={e=>editLoad(l.id,'ratedWatts',Number(e.target.value))}/></label><label>Hours per day<input type="number" min="0" max="24" step="0.5" value={l.hoursPerDay} onChange={e=>editLoad(l.id,'hoursPerDay',Number(e.target.value))}/></label><label>Configured current limit (A) — safety trip, not priority<select value={l.maxCurrent} onChange={e=>editLoad(l.id,'maxCurrent',Number(e.target.value))}>{[...new Set([...CURRENT_LIMITS,l.maxCurrent])].sort((a,b)=>a-b).map(v=><option key={v} value={v}>{v} A{v===5?' (design maximum)':''}</option>)}</select></label>{mode==='hardware'&&<p className="muted">Prototype protection remains at 0.25 A; effective trip is the lower of the selected limit and this ceiling. A corrected user-configured limit can rearm a previously requested load in AUTO; bench and sensor faults still require inspection and manual clearing.</p>}{mode==='hardware'&&<><label>Individual power trip (W; 0 disables)<input disabled={!advanced} type="number" min="0" max="2" step="0.001" value={l.maxPower??0} onChange={e=>editLoad(l.id,'maxPower',Number(e.target.value))}/></label><label>Low bus voltage warning (V; 0 disables)<input disabled={!advanced} type="number" min="0" max="6" step="0.01" value={l.minVoltage??0} onChange={e=>editLoad(l.id,'minVoltage',Number(e.target.value))}/></label><label>High bus voltage warning (V; 0 disables)<input disabled={!advanced} type="number" min="0" max="6" step="0.01" value={l.maxVoltage??0} onChange={e=>editLoad(l.id,'maxVoltage',Number(e.target.value))}/></label><p className="muted">Voltage warnings do not change supply voltage. New thresholds require firmware v0.7.</p></>}<label>Priority<select value={l.priority} onChange={e=>editLoad(l.id,'priority',Number(e.target.value))}>{[1,2,3].map(p=><option key={p} value={p}>{p} — {p===1?'Highest':p===2?'Medium':'Lowest'}</option>)}</select></label><label>Lock against ordinary budget shedding<input type="checkbox" checked={l.locked} onChange={e=>editLoad(l.id,'locked',e.target.checked)}/></label></fieldset>)}<button className="primary" type="submit" disabled={!configReady||saving||commandBusy}>{saving?'Saving…':'Save configuration'}</button>{mode==='hardware'&&<><button type="button" className="outline" disabled={!liveControl||!validateConfig(draft,'hardware')} onClick={()=>sendCommands(draft.loads.filter(l=>loadsRef.current.find(r=>r.id===l.id)?.maxCurrent!==l.maxCurrent).map(l=>'CURRENT '+l.id+' '+l.maxCurrent))}>Apply current limits (keep AUTO)</button><button type="button" className="outline" disabled={!liveControl||controller?.mode!=='MANUAL'||!validateConfig(draft,'hardware')} onClick={()=>sendCommands(['RATE '+draft.tariff,...(uniqueRanks?[priorityCommand(draft.loads)]:draft.loads.map(l=>'PRIORITY '+l.id+' '+l.priority)),...draft.loads.flatMap(l=>['LOCK '+l.id+' '+(l.locked?'ON':'OFF'),'CURRENT '+l.id+' '+l.maxCurrent,...(profiling&&(l.profileAuto??(l.ratedWatts===0))?['PROFILE '+l.id+' AUTO']:['EXPECT '+l.id+' '+l.ratedWatts]),...(advanced?['POWER '+l.id+' '+(l.maxPower??0),'VMIN '+l.id+' 0','VMAX '+l.id+' '+(l.maxVoltage??0),'VMIN '+l.id+' '+(l.minVoltage??0)]:[])])])}>Apply all channel settings (MANUAL)</button><p className="footnote">Save configuration now applies all settings in the existing mode. The separate MANUAL button is retained for bench setup.</p><p role="status">{commandStatus}</p></>}<button type="button" className="outline" disabled={!liveControl} onClick={()=>setDraft(d=>({...d,limitWatts:controller.limit,loads:d.loads.map(l=>{const r=controller.loads.find(x=>x.id===l.id);return r?{...l,priority:r.basePriority??r.priority,locked:r.locked,maxCurrent:r.maxCurrent??l.maxCurrent,ratedWatts:r.profileAuto===true?(r.profilePower??0):r.expectedWatts??l.ratedWatts,profileAuto:r.profileAuto??l.profileAuto,maxPower:r.maxPower??0,minVoltage:r.minVoltage??0,maxVoltage:r.maxVoltage??0}:l})}))}>Read current ESP32 settings</button><p className="footnote">Auto-detect learns only from an already requested, safely operating load; it never energizes a new load. No model identity or electrical rating is guaranteed. Learn each load in MANUAL controller mode before enabling automatic shedding.</p><p className="footnote">Save stores dashboard settings and applies the desired hardware configuration when connected. Commands apply sequentially and may partially succeed; confirm live telemetry. Correcting a configurable trip can queue a requested load for automatic recovery in AUTO. Hard faults remain latched. The separate 0.25 A prototype protection remains active.</p></form></div>}
   <footer>Energy accumulates from observed samples with gaps over 10 seconds excluded. Cost uses the currently configured tariff. Events and readings are saved in SQLite. Storage: {dbStatus}. {mode==='simulation'?'Demonstration data — not physical measurements.':'Hardware telemetry mode.'}</footer>
  </main></div>;
}
