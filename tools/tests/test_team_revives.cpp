// Encounter rules only; native interception is checked with actual game clients.
#include "TeamReviveModel.h"
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace TeamReviveModel;
unsigned assertions = 0;
void require(bool condition, const char* text) { ++assertions; if (!condition) throw std::runtime_error(text); }
std::vector<Player> party() { return {{0,0,0,100,100,true,true}, {1,40,0,0,100,true,true}}; }
int main() {
 try {
  Model m; auto p=party(); require(m.Down(1,p,0), "party death rejected");
  for(unsigned f=1;f<=600;++f) require(m.Tick(p,f).ready.empty(), "time/proximity revived spectator");
  require(m.RegisterEncounter(1,{10,11},false,false), "registration failed");
  require(m.BossDied(10)&&m.Tick(p,601).ready.empty(), "first boss cleared group");
  require(m.BossDied(11)&&m.Tick(p,602).ready.empty(), "unsealed group cleared");
  require(m.RegisterEncounter(1,{10,11},true,false), "sealing failed");
  auto u=m.Tick(p,603);
  require(u.ready.size()==1&&u.ready[0].player==1&&u.ready[0].encounter==1, "full clear did not issue return");
  require(m.IsDowned(1), "returned before native restoration");
  require(m.CommitRestore(1,1,603)&&!m.CommitRestore(1,1,603), "ticket replayed");
  require(m.HasGrace(1,603)&&m.HasGrace(1,902)&&!m.HasGrace(1,903), "five-second boundary wrong");
  require(m.Down(1,p,904)&&m.Tick(p,905).ready.empty(), "old clear revived new death");
  m.BossDied(10); m.BossDied(11);
  require(m.Tick(p,906).ready.empty(), "duplicate boss death replayed clear");
  require(m.RegisterEncounter(2,{20},true,true)&&m.BossDied(20), "final boss setup failed");
  require(m.Tick(p,907).ready.empty(), "stage-ending boss revived spectator");
  require(m.RegisterEncounter(3,{30},true,false)&&m.BossDied(30), "continuing boss setup failed");
  require(m.Tick(p,908).ready.size()==1, "continuing run denied return");
  require(m.Tick(p,909,true).ready.empty()&&m.Tick(p,910).ready.empty(), "ended run retained ticket");
  m.Reset(); p=party(); m.Down(1,p,0); m.RegisterEncounter(1,{10},true,false); m.BossDied(10);
  p[1].connected=false;
  require(m.Tick(p,1).ready.empty()&&m.IsDowned(1), "disconnected spectator returned or lost tombstone");
  p[0].hp=0; m.Down(0,p,2); require(m.Tick(p,3).defeat, "full-party defeat ignored");
  m.Reset(); p=party(); require(!m.Down(99,p,0), "unknown player accepted");
  p[1].x=std::numeric_limits<double>::quiet_NaN(); require(!m.Down(1,p,0), "nonfinite actor accepted");
  p=party(); p.resize(1); require(!m.Down(0,p,0), "solo death intercepted");
  require(!m.RegisterEncounter(0,{1},true,false)&&!m.RegisterEncounter(1,{1,1},true,false), "invalid encounter accepted");
  std::cout<<"PASS: "<<assertions<<" boss-return rule assertions; native behavior requires game QA.\n";
 } catch(const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
}
