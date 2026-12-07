import { useCallback, useEffect, useRef, useState } from 'react';
import { defaultConfig, validateConfig, CURRENT_LIMITS } from './services/config.js';
import { getConfig, saveConfig, getEnergy } from './services/database.js';
import PowerChart from './components/PowerChart.jsx';
import { baseLoads, generateSimulation } from './services/simulation.js';
import { normalizeTelemetry, sumPower } from './services/protocol.js';
import { getEvents, getReadings, postEvent, postReadings } from './services/database.js';
const PAGES = ['Overview', 'Loads', 'History', 'Events', 'Settings'];
const shortTime = time => new Date(time).toLocaleTimeString();
function LoadCard({ load, limit, onToggle, isDemo, stale, wh=0, tariff=0 }) {
  return <article className="panel load"><div className="between"><h3>{load.name}</h3><span className={`tag ${load.enabled?'on':'off'}`}>{stale?'STALE':load.enabled?'ON':'OFF'}</span></div><p className="muted">Priority {load.priority} · {load.voltage.toFixed(1)} V · {load.current.toFixed(2)} A</p><div className="load-watts">{stale?'—':load.watts.toFixed(2)} <small>W</small></div><div className="meter"><div style={{width:`${Math.min(100, load.watts/Math.max(limit,1)*100)}%`}}/></div><p className="muted">{load.locked?'Locked · ':''}Rated {load.ratedWatts??0} W · Limit {load.maxCurrent??5} A</p><p className="muted">{(wh/1000).toFixed(6)} kWh · ${(wh/1000*tariff).toFixed(4)}</p>{!stale&&load.current>(load.maxCurrent??5)&&<p role="alert">Overcurrent warning</p>}<button className="outline" onClick={() => onToggle(load.id)} disabled={!isDemo} title={!isDemo?'Live control is disabled until the firmware command protocol is agreed':''}>{load.enabled?'Turn OFF':'Request ON'}</button></article>;
}
export default function App() {
  const [config,setConfig]=useState(defaultConfig());
  const [draft,setDraft]=useState(defaultConfig());
  const [energy,setEnergy]=useState([]);
  const [clock,setClock]=useState(Date.now());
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
    getConfig(mode).then(c=>{if(!alive)return;configRef.current=c;setConfig(c);setDraft(c);setSocketUrl(c.socketUrl);setLimit(c.limitWatts);limitRef.current=c.limitWatts;setConfigReady(true);}).catch(()=>{if(alive){setDbStatus('Settings unavailable — start backend');}});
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
    setHistory(prev=>[...prev,{ts, watts:sumPower(newLoads)}].slice(-1000)); setLastSample(ts);
    postReadings({source:modeRef.current,loads:newLoads}).then(() => setDbStatus('SQLite connected')).catch(() => setDbStatus('Database offline — reading not saved'));
  },[]);
  useEffect(() => {
    if (mode !== 'simulation' || !configReady) return;
    setConnection('Simulation active');
    const sample = () => {
      const { loads: next, messages }=generateSimulation(loadsRef.current.map(l=>({...l,...configRef.current.loads.find(c=>c.id===l.id)})),limitRef.current);
      record(next); messages.forEach(log);
    };
    sample(); const timer=setInterval(sample,2000); return () => clearInterval(timer);
  },[mode,record,log,configReady]);
  useEffect(() => {
    if (mode !== 'hardware' || !configReady) return;
    let disposed=false;
    let ws;
    try { ws=new WebSocket(socketUrl); } catch { setConnection('Invalid WebSocket URL'); return; }
    wsRef.current=ws; setConnection('Connecting…');
    ws.onopen=()=>{if(!disposed){setConnection('ESP32 connected');log('WebSocket connected')}};
    ws.onmessage=event=>{ if(disposed)return;
      try {const data=JSON.parse(event.data);const parsed=normalizeTelemetry(data);
        if (parsed) { limitRef.current=parsed.limit;setLimit(parsed.limit);setDraftLimit(String(parsed.limit));setDraftPriorities(Object.fromEntries(parsed.loads.map(l=>[l.id,l.priority])));record(parsed.loads.map(l=>({...l,...configRef.current.loads.find(c=>c.id===l.id),priority:l.priority}))); }
        else if(data.type==='event' && typeof data.message==='string') log(data.message.slice(0,300));
      } catch { log('Received invalid WebSocket message'); }
    };
    ws.onerror=()=>{ if(!disposed)setConnection('WebSocket error'); };
    ws.onclose=()=>{ if(!disposed){setConnection('Disconnected');log('WebSocket disconnected')} };
    return ()=>{disposed=true;wsRef.current=null;ws.close()};
  },[mode,socketUrl,log,record,configReady]);
  const switchMode = next=>{
    if(next===mode)return;
    if(next==='simulation'){setLoads(baseLoads());loadsRef.current=baseLoads();setLimit(35);limitRef.current=35;setDraftLimit('35');setDraftPriorities({1:1,2:2,3:3});}
    setConfigReady(false);setEnergy([]);setHistory([]);setLastSample(null);setMode(next);log(`Switched to ${next} mode`);
  };
  const toggleLoad = id => {
    if(mode!=='simulation')return;
    const next=loadsRef.current.map(l=>l.id===id?{...l,enabled:!l.enabled,current:0,watts:0}:l);
    loadsRef.current=next;setLoads(next);log(`Load ${id} toggled from dashboard`);
    const updated=generateSimulation(next,limitRef.current);loadsRef.current=updated.loads;setLoads(updated.loads);updated.messages.forEach(log);
  };
  const save = async event => {
    event.preventDefault();
    if(!validateConfig(draft)){window.alert('Check configuration values and WebSocket URL.');return;}
    try{
      const saved=await saveConfig(mode,draft);configRef.current=saved;setConfig(saved);setDraft(saved);setSocketUrl(saved.socketUrl);
      if(mode==='simulation'){setLimit(saved.limitWatts);limitRef.current=saved.limitWatts;}
      log('Dashboard configuration saved');
    }catch{window.alert('Settings not saved: database unavailable.');}
  };
  const editLoad=(id,key,value)=>setDraft(d=>({...d,loads:d.loads.map(l=>l.id===id?{...l,[key]:value}:l)}));
  const stale=mode==='hardware'&&(connection!=='ESP32 connected'||!lastSample||clock-lastSample>8000);
  const watts = sumPower(loads);
  const energyWh=energy.reduce((n,l)=>n+l.wh,0);
  const expectedDaily=config.loads.reduce((n,l)=>n+l.ratedWatts*l.hoursPerDay/1000,0);
  const current=loads.reduce((n,l)=>n+l.current,0);
  const displayedLoads=loads.map(l=>({...l,...config.loads.find(c=>c.id===l.id),priority:mode==='hardware'?l.priority:config.loads.find(c=>c.id===l.id).priority}));
  const renderLoad=l=><LoadCard key={l.id} load={l} limit={limit} onToggle={toggleLoad} isDemo={mode==='simulation'&&configReady} stale={stale} wh={energy.find(e=>e.id===l.id)?.wh??0} tariff={config.tariff}/>;
  const previousStale=useRef(false);
  useEffect(()=>{if(mode==='hardware'&&stale&&!previousStale.current)log('Controller telemetry unavailable or stale');previousStale.current=stale},[mode,stale,log]);
  return <div className="shell"><aside className="sidebar"><div className="brand">SEMS</div><p className="project-name">ECE 49200 · Senior Design</p><nav aria-label="Pages">{PAGES.map(name=><button key={name} className={page===name?'selected':''} onClick={()=>setPage(name)}>{name}</button>)}</nav><div className="sidebar-bottom">Three-channel prototype<br/>Software v0.5</div></aside><main className="main"><header className="top"><div><h1>{page}</h1><p className="muted">Smart Energy Management System</p></div><span className={`status ${mode==='hardware' && connection!=='ESP32 connected'?'warning':''}`}>● {connection}</span></header>
   {page==='Overview'&&<><div className="metrics"><div className="panel"><div className="muted">Total Power</div><div className="value">{stale?'—':watts.toFixed(2)} <small>W</small></div></div><div className="panel"><div className="muted">Power Limit</div><div className="value">{limit.toFixed(1)} <small>W</small></div></div><div className="panel"><div className="muted">Active Loads</div><div className="value">{stale?'—':loads.filter(l=>l.enabled).length} <small>/ 3</small></div></div><div className="panel"><div className="muted">Recorded Energy</div><div className="value">{(energyWh/1000).toFixed(6)} <small>kWh</small></div></div></div><div className="metrics section"><div className="panel"><div className="muted">Total channel current</div><div className="value">{stale?'—':current.toFixed(3)} <small>A</small></div></div><div className="panel"><div className="muted">Recorded energy cost</div><div className="value">${(energyWh/1000*config.tariff).toFixed(4)}</div></div><div className="panel"><div className="muted">Estimated daily usage</div><div className="value">{expectedDaily.toFixed(3)} <small>kWh</small></div></div><div className="panel"><div className="muted">Estimated daily cost</div><div className="value">${(expectedDaily*config.tariff).toFixed(2)}</div></div></div>{stale&&<p role="alert" className="status warning section">Controller disconnected or telemetry stale. Live readings unavailable.</p>}{!stale&&watts>limit&&<p role="alert" className="status warning section">Power budget exceeded — check locked loads and controller status.</p>}<div className="section-heading"><h2>Connected loads</h2><span className="muted">{mode==='simulation'?'Simulated readings':'ESP32 telemetry'}</span></div><div className="load-grid">{displayedLoads.map(renderLoad)}</div><div className="section"><PowerChart history={history} limit={limit}/></div></>}
   {page==='Loads'&&<><div className="section-heading"><h2>Load management</h2><span className="muted">1 = highest priority</span></div><div className="load-grid">{displayedLoads.map(renderLoad)}</div><p className="footnote">In hardware mode, this UI displays status only until firmware-side controls and command acknowledgements are implemented.</p></>}
   {page==='History'&&<><PowerChart history={history} limit={limit}/><div className="panel section"><div className="panel-title"><h2>Reading history</h2><span className="muted">Saved in SQLite · latest 100 readings shown</span></div><table><thead><tr><th>Time</th><th>Voltage (V)</th><th>Current (A)</th><th>Power (W)</th></tr></thead><tbody>{storedReadings.filter(r=>r.source===mode).slice(0,100).map(s=><tr key={s.id}><td>{new Date(s.ts).toLocaleString()} · Load {s.loadId}</td><td>{s.voltage.toFixed(2)}</td><td>{s.current.toFixed(3)}</td><td>{s.watts.toFixed(2)}</td></tr>)}</tbody></table></div></>}
   {page==='Events'&&<div className="panel"><div className="panel-title"><h2>System events</h2><span className="muted">{dbStatus} · persistent history</span></div><table><thead><tr><th>Time</th><th>Event</th></tr></thead><tbody>{events.map((e,i)=><tr key={e.id ?? `${e.ts}-${i}`}><td>{new Date(e.ts).toLocaleString()}</td><td>{e.loadId ? `Load ${e.loadId}: ` : ''}{e.message}</td></tr>)}</tbody></table></div>}
   {page==='Settings'&&<div className="settings-layout"><div className="panel"><h2>Data source</h2><div className="toggle-group"><button className={mode==='simulation'?'chosen':''} onClick={()=>switchMode('simulation')}>Simulation</button><button className={mode==='hardware'?'chosen':''} onClick={()=>switchMode('hardware')}>ESP32 WebSocket</button></div><label>ESP32 WebSocket URL<input type="url" value={draft.socketUrl} onChange={e=>setDraft(d=>({...d,socketUrl:e.target.value}))} placeholder="ws://192.168.1.50/ws" disabled={mode!=='hardware'}/></label><p className="footnote">Use a URL hosted by the ESP32 on your local Wi-Fi network. Incoming telemetry must follow <code>PROTOCOL.md</code>. No live firmware has been provided.</p><p className="muted">Last sample: {lastSample?new Date(lastSample).toLocaleString():'None yet'}</p></div><form className="panel" onSubmit={save}><h2>Load configuration</h2><label>Maximum power (W)<input type="number" min="0.1" max="1000" step="0.1" value={draft.limitWatts} onChange={e=>setDraft(d=>({...d,limitWatts:Number(e.target.value)}))} disabled={mode==='hardware'}/></label><label>Electricity tariff ($/kWh)<input type="number" min="0" max="10" step="0.001" value={draft.tariff} onChange={e=>setDraft(d=>({...d,tariff:Number(e.target.value)}))}/></label>{draft.loads.map(l=><fieldset key={l.id}><legend>Channel {l.id}</legend><label>Appliance name<input maxLength="60" value={l.name} onChange={e=>editLoad(l.id,'name',e.target.value)}/></label><label>Rated watts<input type="number" min="0" max="1000" value={l.ratedWatts} onChange={e=>editLoad(l.id,'ratedWatts',Number(e.target.value))}/></label><label>Hours per day<input type="number" min="0" max="24" step="0.5" value={l.hoursPerDay} onChange={e=>editLoad(l.id,'hoursPerDay',Number(e.target.value))}/></label><label>Current warning / simulation limit<select value={l.maxCurrent} onChange={e=>editLoad(l.id,'maxCurrent',Number(e.target.value))}>{CURRENT_LIMITS.map(v=><option key={v} value={v}>{v} A</option>)}</select></label><label>Priority<select disabled={mode==='hardware'} value={l.priority} onChange={e=>editLoad(l.id,'priority',Number(e.target.value))}>{[1,2,3].map(p=><option key={p} value={p}>{p}</option>)}</select></label><label>Lock against simulated shedding<input type="checkbox" disabled={mode==='hardware'} checked={l.locked} onChange={e=>editLoad(l.id,'locked',e.target.checked)}/></label></fieldset>)}<button className="primary" type="submit" disabled={!configReady}>Save configuration</button><p className="footnote">Hardware mode saves dashboard metadata only; no physical switching or safety limits are changed.</p></form></div>}
   <footer>Energy accumulates from v0.5 samples with gaps over 10 seconds excluded. Cost uses the currently configured tariff. Events and readings are saved in SQLite. Storage: {dbStatus}. {mode==='simulation'?'Demonstration data — not physical measurements.':'Hardware telemetry mode.'}</footer>
  </main></div>;
}
