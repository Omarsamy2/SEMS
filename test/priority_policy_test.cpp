#include "../embedded/SEMS_3_LOAD_V0_5/priority_policy.h"
#include <cassert>
int main(){
 int ranks[3]={1,2,3};assert(swapRank(ranks,0,2));assert(ranks[0]==2&&ranks[1]==1&&ranks[2]==3);assert(swapRank(ranks,2,1));assert(ranks[0]==2&&ranks[1]==3&&ranks[2]==1);assert(!swapRank(ranks,0,4));assert(!validRanks(1,1,3));assert(validRanks(3,1,2));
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
 assert(correctedThreshold(.10f,.50f,.15f,0,.25f));
 assert(!correctedThreshold(.26f,1.30f,5,0,.25f));
 assert(!correctedThreshold(.10f,.50f,.09f,0,.25f));
 assert(!correctedThreshold(.10f,.50f,.15f,.40f,.25f));
 assert(schedulePermitsOutput(true,759,720,760));assert(!schedulePermitsOutput(true,760,720,760));assert(!schedulePermitsOutput(true,761,720,760));assert(!schedulePermitsOutput(true,-1,720,760));assert(schedulePermitsOutput(false,760,720,760));assert(schedulePermitsOutput(true,1439,1320,360));assert(!schedulePermitsOutput(true,360,1320,360));
 assert(validWindow(480,1080));assert(!validWindow(480,480));assert(!validWindow(1440,0));
 assert(inDailyWindow(480,480,1080));assert(!inDailyWindow(1080,480,1080));assert(inDailyWindow(1380,1320,360));assert(inDailyWindow(120,1320,360));assert(!inDailyWindow(720,1320,360));assert(!inDailyWindow(-1,1320,360));
 assert(canRestore(.03f,.05f,.10f));assert(!canRestore(.07f,.04f,.10f));
 PriorityLoad q[3]={{2,true,false,false,.05f,.06f},{1,false,false,true,0,.06f},{3,false,false,false,0,0}};
 assert(replacementVictim(q,3,1,.05f,.10f)==0);
 assert(replacementVictim(q,3,1,.05f,.05f)==-1);
}
