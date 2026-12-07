import { initialLoads, sumPower } from './protocol.js';
export const baseLoads = () => initialLoads.map(l => ({ ...l }));
export function generateSimulation(loads, limit) {
  const messages=[];
  const next=loads.map(l=>{
    if(!l.enabled)return {...l,current:0,watts:0};
    const baseline=(l.ratedWatts ?? [9.6,14.4,6][l.id-1])/Math.max(l.voltage,0.1);
    const current=Math.max(0,baseline*(0.95+Math.random()*0.1));
    if(current>(l.maxCurrent??5)){
      messages.push(l.name+' shed: simulated overcurrent (safety overrides lock)');
      return {...l,enabled:false,current:0,watts:0};
    }
    return {...l,current,watts:l.voltage*current};
  });
  while(sumPower(next)>limit){
    const candidate=next.filter(l=>l.enabled&&!l.locked).sort((a,b)=>b.priority-a.priority||b.id-a.id)[0];
    if(!candidate)break;
    next[next.findIndex(l=>l.id===candidate.id)]={...candidate,enabled:false,current:0,watts:0};
    messages.push(candidate.name+' shed: aggregate power exceeds '+limit+' W');
  }
  return {loads:next,messages};
}
