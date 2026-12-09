// Preserve unique ranks even when opening older saved settings.
export function normalizePriorities(loads){
  const used=new Set(), assigned=new Map();
  const ordered=[...loads].sort((a,b)=>a.id-b.id);
  for(const l of ordered)if(Number.isInteger(l.priority)&&l.priority>=1&&l.priority<=3&&!used.has(l.priority)){
    used.add(l.priority);assigned.set(l.id,l.priority);
  }
  for(const l of ordered)if(!assigned.has(l.id)){
    const rank=[1,2,3].find(p=>!used.has(p));used.add(rank);assigned.set(l.id,rank);
  }
  return loads.map(l=>({...l,priority:assigned.get(l.id)}));
}
export function swapPriority(loads,id,target){
  const normalized=normalizePriorities(loads);
  const selected=normalized.find(l=>l.id===id);
  if(!selected||![1,2,3].includes(target))return normalized;
  return normalized.map(l=>l.id===id?{...l,priority:target}:l.priority===target?{...l,priority:selected.priority}:l);
}
export function priorityCommand(loads){
  return 'PRIORITIES '+[...normalizePriorities(loads)].sort((a,b)=>a.id-b.id).map(l=>l.priority).join(' ');
}
