#include <WS2tcpip.h>
#include "DuetSpecials.h"
#include "TeamRevives.h"
#include "TeamRunStats.h"
#include "ModuleMain.h"
#include "CodeEvents.h"
#include "NetworkFunctions.h"
#include "ScriptFunctions.h"
#include <map>
#include <set>
#include <string>
#include <climits>
#include <unordered_map>
#include <vector>

namespace DuetSpecials {
namespace {
using Json=nlohmann::json;
using YYTK::RValue;
struct Actor { RValue value; int instance=-1; double hp=0,meter=0,x=0,y=0; std::string special; };
struct Attack { int instance; YYTK::CInstance* pointer; };
struct Effect { std::uint64_t token=0; std::set<int> attacks; };
struct AttackTag { std::uint32_t player; std::uint64_t token; YYTK::CInstance* pointer; };
struct Call { std::uint32_t player; std::uint64_t run; double meter; bool valid; std::vector<Attack> created; };
struct DamageCall { RValue* argument=nullptr; RValue original; };
constexpr size_t maxTrackedAttacks = 128;
DWORD gameThread=0;
Model::Matcher matcher;
std::optional<Model::Pair> currentPair;
std::map<std::uint32_t,Effect> effects;
std::unordered_map<int,AttackTag> family;
std::unordered_map<YYTK::CInstance*,int> attackIDs;
std::vector<Call> calls;
std::array<DamageCall,64> damageCalls;
size_t damageDepth=0;
unsigned callOverflow=0,damageOverflow=0;
std::uint64_t run=0,token=0,accepted=0,duets=0,rejected=0,boosted=0;
Json latest=nullptr,lastAttempt=nullptr,remote=nullptr;
bool active=false,remoteAvailable=false;
std::uint64_t playedSerial=0;
ULONGLONG splashStarted=0;
int cameraIndex=-1;

bool thread() { if(!gameThread)gameThread=GetCurrentThreadId(); return gameThread==GetCurrentThreadId() && g_ModuleInterface; }
bool numeric(const RValue& value,double& number) {
 if(value.m_Kind!=YYTK::VALUE_REAL && value.m_Kind!=YYTK::VALUE_INT32 && value.m_Kind!=YYTK::VALUE_INT64)return false;
 number=value.ToDouble();return std::isfinite(number);
}
bool field(const RValue& actor,const char* name,RValue& value) {
 if(!g_ModuleInterface->CallBuiltin("variable_instance_exists",{actor,name}).ToBoolean())return false;
 value=g_ModuleInterface->CallBuiltin("variable_instance_get",{actor,name});return true;
}
bool numberField(const RValue& actor,const char* name,double& value) { RValue read;return field(actor,name,read)&&numeric(read,value); }
int engineID(const RValue& actor) {
 if(!g_ModuleInterface->CallBuiltin("instance_exists",{actor}).ToBoolean())return -1;
 return g_ModuleInterface->CallBuiltin("variable_instance_get",{actor,"id"}).ToInt32();
}
bool stage() {
 if(!hasConnected||!isHost||playerMap.empty()||!playerManagerInstanceVar)return false;
 RValue room;if(!Aurie::AurieSuccess(g_ModuleInterface->GetBuiltin("room",nullptr,NULL_INDEX,room))||room.ToInt32()==rmTitle)return false;
 RValue paused;return !field(RValue(playerManagerInstanceVar),"paused",paused)||!paused.ToBoolean();
}
bool actor(std::uint32_t id,Actor& output) {
 const auto found=playerMap.find(id);
 if(found==playerMap.end()||TeamRevives::IsSpectating(id))return false;
 output.value=found->second;output.instance=engineID(output.value);
 RValue special;
 if(output.instance<0||!numberField(output.value,"currentHP",output.hp)||output.hp<=0||
 !numberField(output.value,"specialMeter",output.meter)||!numberField(output.value,"x",output.x)||!numberField(output.value,"y",output.y)||
 !field(output.value,"specialid",special)||special.m_Kind!=YYTK::VALUE_STRING)return false;
 output.special=special.ToString();return !output.special.empty()&&output.special.size()<=96;
}
// Damage sources are native instance references or object pointers. Tracked
// pointers and reference IDs resolve without calling the runner on each hit.
int referenceID(const RValue& value) {
    if (value.m_Kind == YYTK::VALUE_REF) return value.ToInt32();
    double id=0;
    if (numeric(value,id) && id>=0 && id<=INT_MAX && std::floor(id)==id) return static_cast<int>(id);
    return -1;
}
const AttackTag* tagged(const RValue& source) {
    int instance=referenceID(source);
    if (source.m_Kind==YYTK::VALUE_OBJECT) {
        const auto found=attackIDs.find(source.ToInstance());
        if (found==attackIDs.end()) return nullptr;
        instance=found->second;
    }
    const auto found=family.find(instance);
    return found==family.end() ? nullptr : &found->second;
}
const AttackTag* ancestry(const RValue& attack) {
    RValue config,source;
    if (field(attack,"config",config) && g_ModuleInterface->CallBuiltin("is_struct",{config}).ToBoolean() &&
        g_ModuleInterface->CallBuiltin("variable_struct_exists",{config,"summonSource"}).ToBoolean()) {
        source=g_ModuleInterface->CallBuiltin("variable_struct_get",{config,"summonSource"});
        if (const auto* tag=tagged(source)) return tag;
    }
    return field(attack,"creator",source) ? tagged(source) : nullptr;
}
bool liveAttack(const Attack& attack) {
    YYTK::CInstance* pointer=nullptr;
    return Aurie::AurieSuccess(g_ModuleInterface->GetInstanceObject(attack.instance,pointer)) && pointer==attack.pointer;
}
void track(const Attack& attack,std::uint32_t player,std::uint64_t effectToken) {
    auto effect=effects.find(player);
    if (effect==effects.end() || effect->second.token!=effectToken || effect->second.attacks.size()>=maxTrackedAttacks ||
        family.find(attack.instance)!=family.end()) return;
    effect->second.attacks.insert(attack.instance);
    family.emplace(attack.instance,AttackTag{player,effectToken,attack.pointer});
    attackIDs[attack.pointer]=attack.instance;
}
void trackDescendant(const Attack& attack) {
    if (family.empty() || family.find(attack.instance)!=family.end()) return;
    if (const auto* parent=ancestry(RValue(attack.instance))) {
        const auto tag=*parent;
        track(attack,tag.player,tag.token);
    }
}
void clearEffect(std::uint32_t player) {
    const auto effect=effects.find(player);
    if (effect==effects.end()) return;
    for (const int instance:effect->second.attacks) {
        const auto found=family.find(instance);
        if (found==family.end()) continue;
        attackIDs.erase(found->second.pointer);
        family.erase(found);
    }
    effects.erase(effect);
}
bool paired(std::uint32_t player,std::uint64_t effectToken) {
    if (!currentPair) return false;
    const auto matches=[&](const auto& activation) { return activation.player==player && activation.token==effectToken; };
    return matches(currentPair->first) || matches(currentPair->second);
}
bool pairActive() {
    if (!currentPair) return false;
    const auto valid=[](const auto& member) {
        const auto effect=effects.find(member.player);
        return effect!=effects.end() && effect->second.token==member.token && !effect->second.attacks.empty();
    };
    if (!valid(currentPair->first) || !valid(currentPair->second) || !stage()) return false;
    const auto alive=[](const auto& member) {
        if (TeamRevives::IsSpectating(member.player)) return false;
        const auto player=playerMap.find(member.player);
        double hp=0;
        return player!=playerMap.end() && numberField(player->second,"currentHP",hp) && hp>0;
    };
    return alive(currentPair->first) && alive(currentPair->second);
}
void prepare() {
    const auto next=TeamRunStats::RunOrdinal();
    if (next==run) return;
    run=next;
    matcher.Reset(run);
    currentPair.reset();
    effects.clear(); family.clear(); attackIDs.clear(); calls.clear(); callOverflow=0;
    accepted=duets=rejected=boosted=token=0;
    playedSerial=0; splashStarted=0; latest=lastAttempt=nullptr; active=false;
}
void announce(std::uint64_t serial) {
 if(!serial||serial==playedSerial)return;
 playedSerial=serial;splashStarted=GetTickCount64();
 const auto sound=g_ModuleInterface->CallBuiltin("asset_get_index",{"snd_menu_confirm"});
 if(sound.ToInt32()>=0)g_ModuleInterface->CallBuiltin("audio_play_sound",{sound,1,false,.45});
}
struct DrawState {
 RValue color,alpha,font,horizontal,vertical;
 DrawState():color(g_ModuleInterface->CallBuiltin("draw_get_color",{})),alpha(g_ModuleInterface->CallBuiltin("draw_get_alpha",{})),
 font(g_ModuleInterface->CallBuiltin("draw_get_font",{})),horizontal(g_ModuleInterface->CallBuiltin("draw_get_halign",{})),vertical(g_ModuleInterface->CallBuiltin("draw_get_valign",{})){}
 ~DrawState(){g_ModuleInterface->CallBuiltin("draw_set_color",{color});g_ModuleInterface->CallBuiltin("draw_set_alpha",{alpha});
 g_ModuleInterface->CallBuiltin("draw_set_font",{font});g_ModuleInterface->CallBuiltin("draw_set_halign",{horizontal});g_ModuleInterface->CallBuiltin("draw_set_valign",{vertical});}
};
void handshake(double cx,double cy,double scale,double alpha) {
 // Original procedural pixel graphic: sleeves, palms and interlocking fingers.
 const auto rect=[&](double x,double y,double w,double h,int color){g_ModuleInterface->CallBuiltin("draw_set_color",{color});
 g_ModuleInterface->CallBuiltin("draw_rectangle",{cx+(x-32)*scale,cy+(y-16)*scale,cx+(x+w-32)*scale,cy+(y+h-16)*scale,false});};
 g_ModuleInterface->CallBuiltin("draw_set_alpha",{alpha});
 rect(1,8,15,24,0x101820);rect(48,8,15,24,0x101820);rect(14,12,17,17,0x101820);rect(32,11,17,18,0x101820);rect(23,21,20,13,0x101820);
 rect(3,10,10,19,0xD89B28);rect(51,10,10,19,0x5267BC);rect(14,14,14,12,0x90BCE9);rect(35,13,14,13,0x6C9CCD);
 rect(24,13,12,7,0x90BCE9);rect(29,17,10,8,0x90BCE9);rect(25,23,15,7,0x6C9CCD);rect(27,29,5,3,0x6C9CCD);
 rect(18,23,5,5,0x90BCE9);rect(22,26,5,5,0x90BCE9);rect(27,28,5,4,0x90BCE9);rect(32,28,5,3,0x90BCE9);
 rect(26,14,9,2,0xBEDBF4);rect(15,15,9,2,0xBEDBF4);rect(38,14,9,2,0xA1C5E5);
}
}

void BeginSpecial(std::uint32_t id) {
    if (!thread() || !hasConnected || !isHost) return;
    prepare();
    if (calls.size()>=8 || callOverflow) { ++callOverflow; return; }
    Actor player;
    const bool valid=run && stage() && actor(id,player);
    calls.push_back({id,run,valid ? player.meter : 0,valid,{}});
}
void ObserveAttackCreated(YYTK::CInstance* attack) {
    if (!attack || !isHost || callOverflow || calls.empty() || !calls.back().valid || !thread()) return;
    auto& created=calls.back().created;
    if (created.size()>=maxTrackedAttacks) return;
    const int instance=engineID(RValue(attack));
    if (instance>=0) created.push_back({instance,attack});
}
void ObserveAttackReady(YYTK::CInstance* attack) {
    if (!attack || !isHost || family.empty() || !thread() || attackIDs.find(attack)!=attackIDs.end()) return;
    const int instance=engineID(RValue(attack));
    if (instance>=0) trackDescendant({instance,attack});
}
void ForgetAttack(YYTK::CInstance* attack) {
    if (!isHost || attackIDs.empty() || !thread()) return;
    const auto pointer=attackIDs.find(attack);
    if (pointer==attackIDs.end()) return;
    const int instance=pointer->second;
    attackIDs.erase(pointer);
    const auto found=family.find(instance);
    if (found==family.end()) return;
    const auto tag=found->second;
    family.erase(found);
    const auto effect=effects.find(tag.player);
    if (effect==effects.end() || effect->second.token!=tag.token) return;
    effect->second.attacks.erase(instance);
    if (effect->second.attacks.empty() && paired(tag.player,tag.token)) active=false;
}
void EndSpecial(std::uint32_t id) {
    if (!thread() || !isHost) return;
    if (callOverflow) { --callOverflow; return; }
    if (calls.empty()) return;
    const auto call=std::move(calls.back());
    calls.pop_back();
    Actor player;
    const bool eligible=call.player==id && call.run==run && call.valid && actor(id,player);
    lastAttempt={{"player_id",id},{"before_meter",call.meter},{"after_meter",eligible ? Json(player.meter) : Json(nullptr)},{"accepted",false}};
    if (!eligible || call.meter<=0 || player.meter>=call.meter-0.000001) { ++rejected; return; }
    ++accepted;
    lastAttempt["accepted"]=true;
    clearEffect(id);
    const auto effectToken=++token;
    effects.emplace(id,Effect{effectToken,{}});
    // The Create callback captures the activation's real instances. Their
    // attack metadata is initialized by the time ExecuteSpecialAttack returns.
    for (const auto& candidate:call.created) {
        if (!liveAttack(candidate)) continue;
        const RValue attack(candidate.instance);
        RValue attackName,creator;
        if (!field(attack,"attackID",attackName) || attackName.m_Kind!=YYTK::VALUE_STRING || attackName.ToString()!=player.special ||
            !field(attack,"creator",creator)) continue;
        const int creatorID=referenceID(creator);
        if (creatorID==player.instance || (creatorID<0 && engineID(creator)==player.instance)) track(candidate,id,effectToken);
    }
    for (const auto& candidate:call.created) if (liveAttack(candidate)) trackDescendant(candidate);
    lastAttempt["created_attacks"]=call.created.size();
    matcher.Advance(timeNum);
    for (const auto& pending:matcher.Pending()) if (pending) {
        Actor current;
        if (actor(pending->player,current)) matcher.UpdatePosition(pending->player,current.x,current.y);
        else matcher.Remove(pending->player);
    }
    const auto pair=matcher.Record({id,run,effectToken,timeNum,player.x,player.y});
    if (pair) {
        currentPair=pair;
        ++duets;
        latest={{"serial",duets},{"frame",timeNum},{"players",{pair->first.player,pair->second.player}},
            {"tokens",{pair->first.token,pair->second.token}},{"damage_multiplier",DamageBonus}};
        announce(duets);
    }
    active=pairActive();
}
void Tick() {
    if (!thread()) return;
    if (!hasConnected) { active=false; return; }
    if (!isHost) return;
    prepare();
    matcher.Advance(timeNum);
    active=pairActive();
}
void Reset() {
    if (!thread()) return;
    matcher.Reset(0); currentPair.reset(); run=token=accepted=duets=rejected=boosted=0;
    effects.clear(); family.clear(); attackIDs.clear(); calls.clear(); callOverflow=0;
    latest=lastAttempt=nullptr; remote=nullptr; remoteAvailable=false; active=false; playedSerial=0; splashStarted=0;
}
RValue& BeforeApplyDamage(YYTK::CInstance* self,YYTK::CInstance*,RValue& value,int count,RValue** args) {
    if (!thread() || !hasConnected || !isHost) return value;
    if (damageDepth>=damageCalls.size() || damageOverflow) { ++damageOverflow; return value; }
    auto& call=damageCalls[damageDepth++];
    call.argument=nullptr;
    if (!active || count<2 || !args || !args[0] || !args[1]) return value;
    const auto* source=tagged(*args[1]);
    if (!source || !paired(source->player,source->token)) return value;
    double amount=0;
    if (!numeric(*args[0],amount) || amount<=0 || amount>=1.0e12 || !pairActive()) return value;
    RValue enemy;
    if (field(RValue(self),"isEnemy",enemy) && enemy.ToBoolean()) {
        call.argument=args[0]; call.original=*args[0]; *args[0]=amount*DamageBonus; ++boosted;
    }
    return value;
}
RValue& AfterApplyDamage(YYTK::CInstance*,YYTK::CInstance*,RValue& value,int,RValue**) {
    if (!thread() || !isHost) return value;
    if (damageOverflow) { --damageOverflow; return value; }
    if (!damageDepth) return value;
    auto& call=damageCalls[--damageDepth];
    if (call.argument) { *call.argument=call.original; call.argument=nullptr; }
    return value;
}
Json Snapshot() {
 if(!thread())return nullptr;if(!isHost&&remoteAvailable)return remote;
 Json pending=Json::array();for(const auto& entry:matcher.Pending())if(entry&&timeNum>=entry->frame&&timeNum-entry->frame<=WindowFrames)
 pending.push_back({{"player_id",entry->player},{"frames_left",WindowFrames-(timeNum-entry->frame)}});
 return {{"schema",2},{"run",run},{"active",active},{"clock",timeNum},{"window_frames",WindowFrames},{"range",PairRange},
 {"damage_multiplier",DamageBonus},{"accepted_specials",accepted},{"duets",duets},{"rejected_attempts",rejected},
 {"boosted_hits",boosted},{"tracked_special_attacks",family.size()},{"pending",pending},{"latest",latest},{"last_attempt",lastAttempt}};
}
bool ValidateRemote(const Json& data) {
 try{
 if(!data.is_object()||data.value("schema",0)!=2||!data.contains("run")||!data["run"].is_number_unsigned()||
 !data.contains("active")||!data["active"].is_boolean()||!data.contains("clock")||!data["clock"].is_number_unsigned()||
 data.value("damage_multiplier",0.0)!=DamageBonus||!data.contains("pending")||!data["pending"].is_array()||data["pending"].size()>4||!data.contains("latest"))return false;
 for(const auto* key:{"accepted_specials","duets","rejected_attempts","boosted_hits","tracked_special_attacks"})
  if(!data.contains(key)||!data[key].is_number_unsigned())return false;
 if(data["duets"].get<std::uint64_t>()>data["accepted_specials"].get<std::uint64_t>()/2)return false;
 if(!data["latest"].is_null()){
  const auto& event=data["latest"];
  if(!event.is_object()||!event.contains("players")||!event["players"].is_array()||event["players"].size()!=2||
  !event["players"][0].is_number_unsigned()||!event["players"][1].is_number_unsigned()||event["players"][0]==event["players"][1]||
  !event.contains("frame")||!event["frame"].is_number_unsigned()||!event.contains("serial")||!event["serial"].is_number_unsigned())return false;
 }
 return true;
 }catch(...){return false;}
}
bool ApplyRemote(const Json& data){if(!thread()||isHost||!ValidateRemote(data))return false;
 if(!remoteAvailable||remote.value("run",std::uint64_t(0))!=data["run"].get<std::uint64_t>()){playedSerial=0;splashStarted=0;}
 remote=data;remoteAvailable=true;
 if(!data["latest"].is_null()&&data["clock"].get<std::uint64_t>()>=data["latest"]["frame"].get<std::uint64_t>()&&
 data["clock"].get<std::uint64_t>()-data["latest"]["frame"].get<std::uint64_t>()<60)announce(data["latest"]["serial"].get<std::uint64_t>());
 return true;}
void Draw() {
 if(!thread()||!hasConnected||TeamRunStats::IsVisible())return;
 if (!isHost && !remoteAvailable) return;
 const auto& event=isHost ? latest : remote["latest"];
 if (event.is_null()) return;
 const bool showing=isHost ? active : remote["active"].get<bool>();
 const auto splashAge=splashStarted ? GetTickCount64()-splashStarted : 1000;
 if (!showing && splashAge>=1000) return;
 DrawState saved;const double width=g_ModuleInterface->CallBuiltin("display_get_gui_width",{}).ToDouble();
 const double height=g_ModuleInterface->CallBuiltin("display_get_gui_height",{}).ToDouble();
 if(splashAge<1000)handshake(width/2,height*.34,3.5,(1.0-static_cast<double>(splashAge)/1000)*.85);
 if(!showing)return;
 Actor first,second;const auto one=event["players"][0].get<std::uint32_t>(),two=event["players"][1].get<std::uint32_t>();
 const auto point=[](std::uint32_t id,Actor& output){const auto p=playerMap.find(id);if(p==playerMap.end()||engineID(p->second)<0)return false;
 return numberField(p->second,"x",output.x)&&numberField(p->second,"y",output.y);};
 if(!point(one,first)||!point(two,second))return;
 if(cameraIndex<0)cameraIndex=g_ModuleInterface->CallBuiltin("asset_get_index",{"obj_Cam"}).ToInt32();
 if(cameraIndex<0)return;
 const auto camera=g_ModuleInterface->CallBuiltin("instance_find",{cameraIndex,0});
 double cx=0,cy=0;if(engineID(camera)<0||!numberField(camera,"x",cx)||!numberField(camera,"y",cy))return;
 const double x1=width/2+first.x-cx,y1=height/2+first.y-cy-12;
 const double x2=width/2+second.x-cx,y2=height/2+second.y-cy-12;
 g_ModuleInterface->CallBuiltin("draw_set_alpha",{.7});g_ModuleInterface->CallBuiltin("draw_set_color",{0xFFF0A0});
 double px=x1,py=y1;
 for(int i=1;i<=12;++i){const double t=static_cast<double>(i)/12;const double wobble=std::sin(t*25+timeNum*.35)*4*std::sin(t*3.141592653589793);
 const double x=x1+(x2-x1)*t,y=y1+(y2-y1)*t+wobble;
 g_ModuleInterface->CallBuiltin("draw_line_width",{px,py,x,y,2.0});px=x;py=y;}
 g_ModuleInterface->CallBuiltin("draw_set_alpha",{1.0});g_ModuleInterface->CallBuiltin("draw_set_font",{-1});
 g_ModuleInterface->CallBuiltin("draw_set_halign",{1});g_ModuleInterface->CallBuiltin("draw_set_valign",{0});
 g_ModuleInterface->CallBuiltin("draw_text",{width/2,38,"DUET  -  SPECIAL DAMAGE x1.5"});
}
}
