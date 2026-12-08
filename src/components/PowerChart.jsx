import { powerAxis, powerSegments } from '../services/chartScale.js';

const timeLabel=ts=>new Date(ts).toLocaleTimeString([], {hour:'2-digit',minute:'2-digit',second:'2-digit'});
export default function PowerChart({ history, limit, hardware=false, stale=false }) {
  const data=history.slice(-80).filter(d=>d&&Number.isFinite(d.ts));
  const segments=powerSegments(data);
  const count=segments.reduce((n,s)=>n+s.length,0);
  const {max,ticks,decimals}=powerAxis(data,hardware);
  const W=920,H=260,left=78,right=25,top=20,bottom=40;
  const start=data[0]?.ts??0,end=data.at(-1)?.ts??start;
  const x=ts=>end>start?left+(ts-start)*(W-left-right)/(end-start):W-right;
  const y=v=>H-bottom-v/max*(H-top-bottom);
  const latest=data.at(-1);
  const hasLatest=Number.isFinite(latest?.watts)&&latest.watts>=0;
  const validLimit=Number.isFinite(limit)&&limit>0;
  const limitVisible=validLimit&&limit<=max;
  return <div className="panel">
    <div className="panel-title"><h2>Power usage</h2><span className="muted">{hardware?'5 V prototype':'Simulation'} · Auto scale · Last {count} readings</span></div>
    <p className="muted">{stale?'Live readings unavailable — showing recent history':hasLatest?'Latest: '+latest.watts.toFixed(hardware?3:2)+' W':'Waiting for a valid reading'} · Axis: 0–{max.toFixed(decimals)} W{validLimit?' · Budget: '+limit.toFixed(hardware?3:2)+' W':''}</p>
    <svg className="power-chart" viewBox={`0 0 ${W} ${H}`} role="img" aria-label="Auto-scaled graph of recent total power in watts">
      {ticks.map(t=><g key={t}><line x1={left} y1={y(t)} x2={W-right} y2={y(t)} stroke="#304257"/><text x={left-9} y={y(t)+4} fill="#9daec4" fontSize="12" textAnchor="end">{t.toFixed(decimals)} W</text></g>)}
      {limitVisible&&<line x1={left} y1={y(limit)} x2={W-right} y2={y(limit)} stroke="#f0b56c" strokeWidth="1.5" strokeDasharray="6 5"/>}
      {segments.map((s,i)=>s.length>1?<polyline key={i} points={s.map(d=>`${x(d.ts)},${y(d.watts)}`).join(' ')} fill="none" stroke="#55d5bd" strokeWidth="2.5" strokeLinejoin="round" strokeLinecap="round"/>:<circle key={i} cx={x(s[0].ts)} cy={y(s[0].watts)} r="3" fill="#55d5bd"/>)}
      {hasLatest&&<circle cx={x(latest.ts)} cy={y(latest.watts)} r="4" fill="#55d5bd"><title>{timeLabel(latest.ts)}: {latest.watts.toFixed(3)} W</title></circle>}
      {count===0&&<text x={(left+W-right)/2} y={(top+H-bottom)/2} textAnchor="middle" fill="#9daec4" fontSize="13">No valid power readings yet</text>}
      {data.length>0&&<>{end>start&&<text x={left} y={H-12} fill="#9daec4" fontSize="12">{timeLabel(start)}</text>}<text x={W-right} y={H-12} fill="#9daec4" fontSize="12" textAnchor="end">{timeLabel(end)}</text></>}
    </svg>
    <div className="chart-legend"><span className="legend-line"/> Total power {limitVisible&&<><span className="legend-line threshold"/> Power budget</>}</div>
    {validLimit&&!limitVisible&&<p className="footnote">Power budget is above the visible scale; the budget is unchanged. The dashed budget line appears when it is within the plotted range.</p>}
    <p className="footnote">Scale follows the last 80 samples, including measured peaks. Gaps indicate unavailable samples; graph scaling does not affect protection or load control.</p>
  </div>;
}
