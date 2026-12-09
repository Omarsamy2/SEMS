#pragma once

// Arduino inserts generated .ino function prototypes after the includes.
// Declare the custom parameter type before those prototypes are encountered.
struct Channel;
// Pure, deterministic priority policy. Smaller rank and channel index win.
struct PriorityLoad {
  int priority;
  bool enabled, locked, pending;
  float watts, restoreWatts;
};
inline bool outranks(const PriorityLoad *loads,int a,int b){
  return loads[a].priority<loads[b].priority ||
    (loads[a].priority==loads[b].priority && a<b);
}
inline int lowestRunning(const PriorityLoad *loads,int count,int higher=-1){
  int candidate=-1;
  for(int i=0;i<count;i++)if(loads[i].enabled&&!loads[i].locked&&
    (higher<0||outranks(loads,higher,i))&&
    (candidate<0||outranks(loads,candidate,i)))candidate=i;
  return candidate;
}
inline int highestPending(const PriorityLoad *loads,int count){
  int candidate=-1;
  for(int i=0;i<count;i++)if(loads[i].pending&&
    (candidate<0||outranks(loads,i,candidate)))candidate=i;
  return candidate;
}
// Use a small proportional margin for sub-watt prototypes; retain conservative estimates.
// A corrected user limit may rearm only below the independent bench ceiling.
inline bool correctedThreshold(float amps,float watts,float limit,float powerLimit,float bench){
  return amps>=0&&watts>=0&&amps<=limit&&amps<bench&&(powerLimit==0||watts<=powerLimit);
}
inline float restoreMargin(float budget){return budget*.05f<.02f?budget*.05f:.02f;}
inline bool canRestore(float total,float need,float budget){return need>0&&total+need<=budget-restoreMargin(budget);}
// Return one lower-priority victim only if releasing sufficient lower-priority
// capacity could admit the higher-priority pending load. Re-measure after each.
inline int replacementVictim(const PriorityLoad *loads,int count,int higher,float total,float budget){
  if(higher<0)return -1;
  float reclaim=0;
  for(int i=0;i<count;i++)if(loads[i].enabled&&!loads[i].locked&&outranks(loads,higher,i))reclaim+=loads[i].watts;
  const float remaining=total-reclaim>0?total-reclaim:0;
  if(!canRestore(remaining,loads[higher].restoreWatts,budget))return -1;
  return lowestRunning(loads,count,higher);
}

inline bool validRanks(int a,int b,int c){
  return a>=1&&a<=3&&b>=1&&b<=3&&c>=1&&c<=3&&a!=b&&a!=c&&b!=c;
}
inline bool swapRank(int (&ranks)[3],int index,int target){
  if(index<0||index>=3||target<1||target>3||!validRanks(ranks[0],ranks[1],ranks[2]))return false;
  for(int i=0;i<3;i++)if(ranks[i]==target){
    const int old=ranks[index];ranks[index]=target;ranks[i]=old;return true;
  }
  return false;
}

inline bool validWindow(int start,int end){return start>=0&&start<1440&&end>=0&&end<1440&&start!=end;}
inline bool inDailyWindow(int minute,int start,int end){return minute>=0&&minute<1440&&validWindow(start,end)&&(start<end?(minute>=start&&minute<end):(minute>=start||minute<end));}

// Enabled schedules act as an exclusive output permission, even in MANUAL.
inline bool schedulePermitsOutput(bool enabled,int minute,int start,int end){return !enabled||inDailyWindow(minute,start,end);}
