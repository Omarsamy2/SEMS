#include "../embedded/SEMS_3_LOAD_V0_5/priority_policy.h"
#include <cassert>
int main(){
 PriorityLoad p[3]={{1,true,false,false,.30f,.36f},{2,true,false,false,.26f,.32f},{3,true,false,false,.26f,.32f}};
 assert(lowestRunning(p,3)==2);
 p[2].locked=true;assert(lowestRunning(p,3)==1);
 p[1].priority=1;assert(lowestRunning(p,3)==1);
 p[1].locked=true;assert(lowestRunning(p,3)==0);
 p[0].locked=true;assert(lowestRunning(p,3)==-1);
 p[0]={1,false,false,true,0,.36f};p[1]={2,true,false,false,.26f,.32f};p[2]={3,true,false,false,.26f,.32f};
 assert(highestPending(p,3)==0);
 assert(replacementVictim(p,3,0,.52f,.70f)==2);
 assert(replacementVictim(p,3,0,.52f,.30f)==-1);
 p[2].locked=true;assert(replacementVictim(p,3,0,.52f,.70f)==1);
 p[1].locked=true;assert(replacementVictim(p,3,0,.52f,.70f)==-1);
 p[1].pending=true;p[1].priority=1;assert(highestPending(p,3)==0);
 p[0].pending=false;assert(highestPending(p,3)==1);
}
