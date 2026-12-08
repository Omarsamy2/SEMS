// Display-only scaling; never use these values for power control.
export function powerAxis(history, hardware=false) {
  const readings=history.map(d=>d?.watts).filter(v=>Number.isFinite(v)&&v>=0);
  const peak=readings.reduce((max,v)=>Math.max(max,v),0);
  const target=Math.max(hardware?0.05:1,peak*1.15);
  const magnitude=10**Math.floor(Math.log10(target));
  const factor=[1,2,4,5,8,10].find(n=>n*magnitude>=target*(1-1e-12))??10;
  const max=Number((factor*magnitude).toPrecision(12));
  const intervals=factor===5?5:4;
  const step=max/intervals;
  const decimals=Math.min(12,Math.max(0,-Math.floor(Math.log10(step)))+(Math.abs(step*10**Math.max(0,-Math.floor(Math.log10(step)))-Math.round(step*10**Math.max(0,-Math.floor(Math.log10(step)))))>1e-8?1:0));
  const ticks=Array.from({length:intervals+1},(_,i)=>Number((step*i).toPrecision(12)));
  return {max,ticks,decimals};
}
// A gap or invalid sample breaks the plotted line instead of implying continuous data.
export function powerSegments(history,gapMs=8000) {
  const segments=[];let segment=[];
  for(const sample of history){
    if(!sample||!Number.isFinite(sample.ts)||!Number.isFinite(sample.watts)||sample.watts<0){
      if(segment.length)segments.push(segment);segment=[];continue;
    }
    if(segment.length&&(sample.ts-segment.at(-1).ts>gapMs||sample.ts<segment.at(-1).ts)){
      segments.push(segment);segment=[];
    }
    segment.push(sample);
  }
  if(segment.length)segments.push(segment);
  return segments;
}
