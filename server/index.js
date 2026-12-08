import { defaultConfig, validateConfig } from '../src/services/config.js';
import http from 'node:http';
import { validControllerCommand } from '../src/services/commands.js';
import { DatabaseSync } from 'node:sqlite';
import { mkdirSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const dataFolder = path.resolve(here, '..', 'data');
mkdirSync(dataFolder, { recursive: true });
const db = new DatabaseSync(path.join(dataFolder, 'sems.db'));
db.exec(`PRAGMA journal_mode = WAL;
CREATE TABLE IF NOT EXISTS load_events (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  timestamp_ms INTEGER NOT NULL,
  source TEXT NOT NULL CHECK(source IN ('simulation','hardware','system')),
  load_id INTEGER CHECK(load_id BETWEEN 1 AND 3),
  message TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS power_readings (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  timestamp_ms INTEGER NOT NULL,
  source TEXT NOT NULL CHECK(source IN ('simulation','hardware')),
  load_id INTEGER NOT NULL CHECK(load_id BETWEEN 1 AND 3),
  voltage_v REAL NOT NULL,
  current_a REAL NOT NULL,
  power_w REAL NOT NULL,
  enabled INTEGER NOT NULL CHECK(enabled IN (0,1))
);
CREATE TABLE IF NOT EXISTS dashboard_settings (source TEXT PRIMARY KEY, config_json TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS energy_totals (source TEXT NOT NULL, load_id INTEGER NOT NULL, wh REAL NOT NULL DEFAULT 0, last_ts INTEGER, last_watts REAL, PRIMARY KEY(source,load_id));
CREATE INDEX IF NOT EXISTS events_recent ON load_events(timestamp_ms DESC);
CREATE INDEX IF NOT EXISTS readings_recent ON power_readings(timestamp_ms DESC);`);
const insertEvent = db.prepare('INSERT INTO load_events(timestamp_ms,source,load_id,message) VALUES(?,?,?,?)');
const insertReading = db.prepare('INSERT INTO power_readings(timestamp_ms,source,load_id,voltage_v,current_a,power_w,enabled) VALUES(?,?,?,?,?,?,?)');
const eventsQuery = db.prepare('SELECT id,timestamp_ms AS ts,source,load_id AS loadId,message FROM load_events ORDER BY id DESC LIMIT ?');
const readingsQuery = db.prepare('SELECT id,timestamp_ms AS ts,source,load_id AS loadId,voltage_v AS voltage,current_a AS current,power_w AS watts,enabled FROM power_readings ORDER BY id DESC LIMIT ?');
const readConfig=db.prepare('SELECT config_json FROM dashboard_settings WHERE source=?');
const saveConfig=db.prepare('INSERT INTO dashboard_settings VALUES(?,?) ON CONFLICT(source) DO UPDATE SET config_json=excluded.config_json');
const readEnergy=db.prepare('SELECT load_id AS id, wh FROM energy_totals WHERE source=? ORDER BY load_id');
const prevEnergy=db.prepare('SELECT * FROM energy_totals WHERE source=? AND load_id=?');
const upsertEnergy=db.prepare('INSERT INTO energy_totals VALUES(?,?,?,?,?) ON CONFLICT(source,load_id) DO UPDATE SET wh=excluded.wh,last_ts=excluded.last_ts,last_watts=excluded.last_watts');
const PORT=Number(process.env.SEMS_API_PORT || 3001);
function send(res,status,data){res.writeHead(status,{'Content-Type':'application/json; charset=utf-8','Cache-Control':'no-store'});res.end(JSON.stringify(data));}
function validNum(n,max=10000){return typeof n==='number'&&Number.isFinite(n)&&n>=0&&n<=max;}
function boundedLimit(url){const n=Number(url.searchParams.get('limit')||100);return Number.isInteger(n)&&n>=1&&n<=1000?n:null;}
// Only the configured private IPv4 controller, fixed port/path, no redirects.
function telemetryUrl(value){
  const u=new URL(value);
  const a=u.hostname.split('.').map(Number);
  if(u.protocol!=='http:'||u.username||u.password||u.port&&u.port!=='80'||u.pathname!=='/api/telemetry'||u.search||u.hash||
    a.length!==4||a.some(n=>!Number.isInteger(n)||n<0||n>255)||
    !(a[0]===10||a[0]===192&&a[1]===168||a[0]===172&&a[1]>=16&&a[1]<=31))throw new Error('Use a private IPv4 ESP32 telemetry URL');
  return u;
}
const server=http.createServer(async(req,res)=>{
  const url=new URL(req.url,'http://localhost');
  if(req.method==='GET'&&url.pathname==='/api/health')return send(res,200,{ok:true,database:'SQLite',storage:'data/sems.db'});
  const selectedSource=url.searchParams.get('source')||'simulation';
  if(['/api/config','/api/energy'].includes(url.pathname)&&!['simulation','hardware'].includes(selectedSource))return send(res,400,{error:'Invalid source'});
  if(req.method==='GET'&&url.pathname==='/api/config')return send(res,200,{config:JSON.parse(readConfig.get(selectedSource)?.config_json||JSON.stringify(defaultConfig(selectedSource)))});
  if(req.method==='GET'&&url.pathname==='/api/controller/telemetry'){
    try{
      const config=JSON.parse(readConfig.get('hardware')?.config_json||JSON.stringify(defaultConfig('hardware')));
      const response=await fetch(telemetryUrl(config.socketUrl),{signal:AbortSignal.timeout(2500),redirect:'error'});
      if(!response.ok)throw new Error('Controller HTTP error');
      const raw=await response.text();
      if(raw.length>20000)throw new Error('Invalid telemetry size');
      return send(res,200,JSON.parse(raw));
    }catch{return send(res,503,{error:'ESP32 unavailable; check IP and Wi-Fi'});}
  }
  if(req.method==='POST'&&url.pathname==='/api/controller/command'){
    const token=process.env.SEMS_CONTROL_TOKEN||'';
    if(token.length<24)return send(res,503,{error:'Set SEMS_CONTROL_TOKEN on the local backend'});
    // Require JSON and local browser origin; prevent cross-site form commands.
    if(!/^application\/json(?:;|$)/i.test(req.headers['content-type']||'')||
       (req.headers.origin&&!/^http:\/\/(127\.0\.0\.1|localhost):(5173|4173|3001)$/.test(req.headers.origin)))
      return send(res,403,{error:'Local JSON requests only'});
    try{
      let body='';for await(const chunk of req){body+=chunk;if(body.length>1024)return send(res,413,{error:'Command too large'});}
      const {command}=JSON.parse(body);
      if(!validControllerCommand(command))return send(res,400,{error:'Invalid controller command'});
      const config=JSON.parse(readConfig.get('hardware')?.config_json||JSON.stringify(defaultConfig('hardware')));
      const target=telemetryUrl(config.socketUrl);target.pathname='/api/command';
      const reply=await fetch(target,{method:'POST',headers:{'Content-Type':'text/plain','X-SEMS-Token':token},body:command,signal:AbortSignal.timeout(2500),redirect:'error'});
      if(reply.status===409){
        const telemetry=await reply.json();
        return send(res,409,{error:'ESP32 rejected '+command+(telemetry.supply_ready===false?'; supply interlock active':'; inspect channel fault and limits'),telemetry});
      }
      if(reply.status===403)return send(res,502,{error:'ESP32 authentication rejected; match backend token to firmware'});
      if(!reply.ok)return send(res,502,{error:'ESP32 rejected '+command+' (HTTP '+reply.status+')'});
      return send(res,200,{ok:true,telemetry:await reply.json()});
    }catch{return send(res,503,{error:'Command not confirmed; check controller state before retrying'});}
  }
  if(req.method==='GET'&&url.pathname==='/api/energy')return send(res,200,{loads:readEnergy.all(selectedSource)});
  if(req.method==='GET'&&url.pathname==='/api/events'){
    const limit=boundedLimit(url);return limit?send(res,200,{events:eventsQuery.all(limit)}):send(res,400,{error:'limit must be 1–1000'});
  }
  if(req.method==='GET'&&url.pathname==='/api/readings'){
    const limit=boundedLimit(url);return limit?send(res,200,{readings:readingsQuery.all(limit)}):send(res,400,{error:'limit must be 1–1000'});
  }
  if(req.method!=='POST'||!['/api/events','/api/readings','/api/config'].includes(url.pathname))return send(res,404,{error:'Not found'});
  let text='';
  try {for await(const chunk of req){text+=chunk;if(text.length>65536)return send(res,413,{error:'Request too large'});}}
  catch{return send(res,400,{error:'Could not read body'});}
  let input;try{input=JSON.parse(text)}catch{return send(res,400,{error:'Invalid JSON'});}
  const ts=Date.now();
  if(url.pathname==='/api/config'){
    if(!validateConfig(input,selectedSource))return send(res,400,{error:'Invalid configuration'});
    saveConfig.run(selectedSource,JSON.stringify(input));
    return send(res,200,{config:input});
  }
  if(url.pathname==='/api/events'){
    const {message,source,loadId=null}=input||{};
    if(typeof message!=='string'||!message.trim()||message.length>300||!['simulation','hardware','system'].includes(source)||!(loadId===null||Number.isInteger(loadId)&&loadId>=1&&loadId<=3))return send(res,400,{error:'Invalid event'});
    const result=insertEvent.run(ts,source,loadId,message.trim());return send(res,201,{id:Number(result.lastInsertRowid),ts});
  }
  const {loads,source}=input||{};
  if(!['simulation','hardware'].includes(source)||!Array.isArray(loads)||loads.length!==3||new Set(loads.map(l=>l?.id)).size!==3||loads.some(l=>!l||!Number.isInteger(l.id)||l.id<1||l.id>3||!(source==='hardware'&&l.online===false)&&(!(typeof l.enabled==='boolean'||source==='hardware'&&l.enabled===null)||!validNum(l.voltage,100)||!(typeof l.current==='number'&&Number.isFinite(l.current)&&Math.abs(l.current)<=100)||!validNum(l.watts,10000))))return send(res,400,{error:'Expected three valid load readings'});
  db.exec('BEGIN');
  try {for(const load of loads){
    const old=prevEnergy.get(source,load.id);
    if(load.online===false){upsertEnergy.run(source,load.id,old?.wh||0,null,null);continue;}
    // Legacy schema cannot encode unknown relay state: - do not persist fictitious on/off.
    if(typeof load.enabled==='boolean')insertReading.run(ts,source,load.id,load.voltage,load.current,load.watts,Number(load.enabled));
    const dt=old?.last_ts!=null?ts-old.last_ts:0;
    const wh=(old?.wh||0)+(dt>0&&dt<=10000?(old.last_watts+load.watts)*0.5*dt/3600000:0);
    upsertEnergy.run(source,load.id,wh,ts,load.watts);
  }db.exec('COMMIT');}
  catch(error){db.exec('ROLLBACK');return send(res,500,{error:'Database write failed'});}
  return send(res,201,{ts,rows:3});
});
server.listen(PORT,'127.0.0.1',()=>console.log(`SEMS SQLite API running at http://127.0.0.1:${PORT}\nDatabase: ${path.join(dataFolder,'sems.db')}`));
