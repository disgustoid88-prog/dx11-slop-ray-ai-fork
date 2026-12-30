#pragma once
// DX11 Slop-Ray AI Fork: tools for combat AI mods. The engine only offers tools here, the decisions stay in Lua.
//
// Every tool is OFF until a script calls slopray_ai.enable(true), and it is off again when the level is left. While it is
// off, and for every value that no script has set, each hook returns the engine's own number, so the game runs as before.
//
// Lua (module slopray_ai), all of it in slopray_ai.cpp:
//   version(), name(), has(value_name)
//   enable(bool), enabled()
//   set_all(value_name, number), clear_all(value_name)              for every stalker
//   set(npc, value_name, number), clear(npc, value_name), clear_npc(npc)   for one stalker, wins over set_all
//   get(npc, value_name)                                            the value in use, -1 when none is set
//   set_throw_point(npc, vector), clear_throw_point(npc)            his next throws go there instead of at the enemy
//   used(value_name)                                                how often the engine used it since the level started
//
// Orders (version 2): a script says what one man does with his legs, his body and his eyes, for ms milliseconds. As long as
// the order runs it is the last word: whatever other scripts or the engine's own combat planner set meanwhile is put back
// before he moves. What the order does not name stays free. It ends by itself, so a mod that stops renewing it frees him.
//   order(npc, ms)                                                  starts a new, empty order; false: not possible now
//   order_way(npc, level_vertex)                                    he goes there
//   order_gait(npc, movement, body, mental)                         move.* numbers, -1 = free
//   order_look_way(npc), order_look_at(npc, vector)                 where his head and gun point
//   order_off(npc), order_on(npc)
//   order_kept(what)      "way", "movement", "body", "mental", "look": how often somebody else's word was put back
//   held(npc)             ms since his gun waits for hold_shot, 0 = it does not wait
//
// A new tool: one line in EValue, one line in kValues (slopray_ai.cpp), one hook. Values are found by name, so a mod
// asks has("name") and works on without it when the exe is older.
class CAI_Stalker;

namespace SlopRayAI
{
constexpr u32 kVersion = 2;

enum EValue : u32
{
	eTurnAngle = 0, // "turn_angle"   degrees: a standing man turns his body when his head is this far off it
	eClipTurn,      // "clip_turn"    degrees: the same while a script animation plays and he fights with a gun
	eClipAim,       // "clip_aim"     degrees: a gun this close to his aim shoots where he aims while a script animation plays
	eThrowAngle,    // "throw_angle"  degrees above the horizon: how steep he throws
	eThrowSpread,   // "throw_spread" 0 to 0.9: how much the strength of a throw varies (the engine: 0.25)
	eThrowMiss,     // "throw_miss"   metres: how far beside the target he throws (the engine: 2 to 5)
	eThrowMax,      // "throw_max"    metres: farther than this he throws flat (the engine: 30 to 60 by difficulty)
	eFullRate,      // "full_rate"    metres from the camera: he and his gun are updated every frame while he fights
	eHoldShot,      // "hold_shot"    degrees: the trigger waits while his gun points farther than this off his aim in a script animation
	eValueCount
};

enum EKept : u32
{
	eKeptWay = 0,
	eKeptMovement,
	eKeptBody,
	eKeptMental,
	eKeptLook,
	eKeptCount
};

enum ELook : u32
{
	eLookFree = 0,
	eLookWay,
	eLookAt
};

struct Order
{
	u32 till = 0;
	u32 way = u32(-1);
	int movement = -1, body = -1, mental = -1;
	ELook look = eLookFree;
	Fvector at;
};

// Kept in CAI_Stalker, one per man.
struct Values
{
	float value[eValueCount];
	u32 mask = 0; // bit i: value[i] is set
	bool has_throw_point = false;
	Fvector throw_point;
	Order order;
	u32 held_since = 0; // hold_shot: his gun waits since then
	u32 held_last = 0;
};

extern bool g_on;
IC bool On() { return g_on; }

// CLevel::~CLevel
void Reset();
// CLevel::script_register
void script_register(lua_State* L);

// The hooks. Each gets the engine's own number and gives back the one to use.
// CSightManager::update
void TurnLimits(const CAI_Stalker& npc, float& left, float& right);
// CAI_Stalker::g_fireParams, while a script animation plays: D is the way the gun points
void ClipAim(const CAI_Stalker& npc, Fvector& direction);
// CAI_Stalker::update_throw_params and throw_target
float ThrowMax(const CAI_Stalker& npc, float engine);
float ThrowTime(const CAI_Stalker& npc, const Fvector& way, float gravity, float engine);
float ThrowSpread(const CAI_Stalker& npc, float engine);
float ThrowMiss(const CAI_Stalker& npc, float engine);
bool HasThrowPoint(const CAI_Stalker& npc);
Fvector ThrowPoint(const CAI_Stalker& npc, const Fvector& engine);
// CAI_Stalker::AlwaysTheCrow and CWeapon::AlwaysTheCrow
bool FullRate(const CAI_Stalker& npc);
// CWeaponMagazined::state_Fire: true = no round now
bool HoldShot(CObject* owner, const Fvector& direction);
// CAI_Stalker::Think, between the brain and the movement
void ApplyOrder(CAI_Stalker& npc);
// CAI_Stalker::UpdateCL, before the sight is updated
void ApplyOrderLook(CAI_Stalker& npc);
} // namespace SlopRayAI
