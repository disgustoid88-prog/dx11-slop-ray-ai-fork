// DX11 Slop-Ray AI Fork: see slopray_ai.h.
#include "pch_script.h"
#include "slopray_ai.h"
#include "ai/stalker/ai_stalker.h"
#include "script_game_object.h"
#include "stalker_animation_manager.h"
#include "stalker_movement_manager_smart_cover.h"
#include "memory_manager.h"
#include "enemy_manager.h"
#include "inventory.h"
#include "weapon.h"
#include "sight_manager.h"
#include "sight_action.h"
#include "level_graph.h"
#include "movement_manager_space.h"
#include "restricted_object.h"
#include "ai_space.h"

#include <atomic>

namespace SlopRayAI
{
bool g_on = false;

namespace
{
struct ValueInfo
{
	LPCSTR name;
	float low, high;
};

// Same order as EValue.
constexpr ValueInfo kValues[] = {
	{"turn_angle", 1.f, 180.f},
	{"clip_turn", 1.f, 180.f},
	{"clip_aim", 0.f, 60.f},
	{"throw_angle", 5.f, 80.f},
	{"throw_spread", 0.f, .9f},
	{"throw_miss", 0.f, 20.f},
	{"throw_max", 5.f, 150.f},
	{"full_rate", 0.f, 300.f},
	{"hold_shot", 5.f, 180.f},
};
static_assert(sizeof(kValues) / sizeof(kValues[0]) == eValueCount, "kValues must follow EValue");

Values s_all; // set_all: for everybody without a value of his own
std::atomic<u32> s_used[eValueCount];

constexpr LPCSTR kKept[] = {"way", "movement", "body", "mental", "look"};
static_assert(sizeof(kKept) / sizeof(kKept[0]) == eKeptCount, "kKept must follow EKept");
std::atomic<u32> s_kept[eKeptCount];
constexpr u32 kOrderMax = 5000; // ms: an order that nobody renews never holds him longer

int Find(LPCSTR name)
{
	if (!name)
		return -1;
	for (u32 i = 0; i < eValueCount; ++i)
		if (!xr_strcmp(kValues[i].name, name))
			return int(i);
	return -1;
}

bool Get(const CAI_Stalker& npc, EValue id, float& result)
{
	u32 const bit = 1u << u32(id);
	Values const& own = npc.slopray_ai_values();
	if (own.mask & bit)
		result = own.value[id];
	else if (s_all.mask & bit)
		result = s_all.value[id];
	else
		return false;
	return true;
}

void Used(EValue id)
{
	s_used[id].fetch_add(1, std::memory_order_relaxed);
}

bool Store(Values& values, LPCSTR name, float number)
{
	int const id = Find(name);
	if (id < 0 || !_valid(number))
		return false;
	clamp(number, kValues[id].low, kValues[id].high);
	values.value[id] = number;
	values.mask |= 1u << u32(id);
	return true;
}

void Forget(Values& values, LPCSTR name)
{
	int const id = Find(name);
	if (id >= 0)
		values.mask &= ~(1u << u32(id));
}

// He is up, he has an enemy and a gun in his hands. Campers, wounded men and scenes keep the engine's behaviour.
bool Fights(const CAI_Stalker& npc)
{
	if (!npc.g_Alive() || npc.wounded() || npc.animation_movement_controlled())
		return false;
	if (!npc.memory().enemy().selected())
		return false;
	return smart_cast<const CWeapon*>(npc.inventory().ActiveItem()) != nullptr;
}

void Kept(EKept id)
{
	s_kept[id].fetch_add(1, std::memory_order_relaxed);
}

// Wounded men, scenes and smart covers belong to the engine.
bool CanObey(const CAI_Stalker& npc)
{
	return npc.g_Alive() && !npc.wounded() && !npc.animation_movement_controlled() && !npc.GetScriptControl() &&
		!npc.movement().current_params().cover() && !npc.movement().entering_smart_cover_with_animation();
}

bool OrderRuns(const CAI_Stalker& npc)
{
	return On() && Device.dwTimeGlobal < npc.slopray_ai_values().order.till && CanObey(npc);
}

bool ClipPlays(const CAI_Stalker& npc)
{
	return !npc.animation().script_animations().empty();
}

CAI_Stalker* Stalker(CScriptGameObject* object)
{
	return object ? object->object().cast_stalker() : nullptr;
}
} // namespace

void Reset()
{
	g_on = false;
	s_all = Values();
	for (std::atomic<u32>& count : s_used)
		count.store(0, std::memory_order_relaxed);
	for (std::atomic<u32>& count : s_kept)
		count.store(0, std::memory_order_relaxed);
}

void TurnLimits(const CAI_Stalker& npc, float& left, float& right)
{
	if (!On())
		return;
	float degrees;
	EValue id = eTurnAngle;
	if (ClipPlays(npc))
	{
		id = eClipTurn;
		if (!Get(npc, id, degrees) || !Fights(npc))
			return;
	}
	else if (!Get(npc, id, degrees))
		return;
	left = right = deg2rad(degrees);
	Used(id);
}

void ClipAim(const CAI_Stalker& npc, Fvector& direction)
{
	float degrees;
	if (!On() || !Get(npc, eClipAim, degrees) || !ClipPlays(npc) || !Fights(npc))
		return;
	MonsterSpace::SBoneRotation const& head = npc.movement().m_head;
	Fvector aim;
	aim.setHP(-head.current.yaw, -head.current.pitch);
	// The gun points somewhere else (he reloads, he gets up): the bullet goes where the gun points.
	if (Fvector(direction).normalize_safe().dotproduct(aim) < _cos(deg2rad(degrees)))
		return;
	direction = aim;
	Used(eClipAim);
}

float ThrowMax(const CAI_Stalker& npc, float engine)
{
	float metres;
	if (!On() || !Get(npc, eThrowMax, metres))
		return engine;
	Used(eThrowMax);
	return metres;
}

// way: from the hand to the target. The flight time decides the whole curve (TransferenceToThrowVel), so a throw at the
// angle a needs the time in which it falls from the height that a straight line at this angle would reach there.
float ThrowTime(const CAI_Stalker& npc, const Fvector& way, float gravity, float engine)
{
	float degrees;
	if (!On() || !Get(npc, eThrowAngle, degrees) || gravity <= EPS_L)
		return engine;
	float const flat = _sqrt(way.x * way.x + way.z * way.z);
	float const fall = flat * tanf(deg2rad(degrees)) - way.y;
	if (flat < .5f || fall < .1f) // too close, or he cannot reach it at this angle
		return engine;
	Used(eThrowAngle);
	return _sqrt(2.f * fall / gravity);
}

float ThrowSpread(const CAI_Stalker& npc, float engine)
{
	float part;
	if (!On() || !Get(npc, eThrowSpread, part))
		return engine;
	Used(eThrowSpread);
	return part;
}

float ThrowMiss(const CAI_Stalker& npc, float engine)
{
	float metres;
	if (!On() || !Get(npc, eThrowMiss, metres))
		return engine;
	Used(eThrowMiss);
	return metres;
}

bool HasThrowPoint(const CAI_Stalker& npc)
{
	return On() && npc.slopray_ai_values().has_throw_point;
}

Fvector ThrowPoint(const CAI_Stalker& npc, const Fvector& engine)
{
	return HasThrowPoint(npc) ? npc.slopray_ai_values().throw_point : engine;
}

bool FullRate(const CAI_Stalker& npc)
{
	float metres;
	if (!On() || !Get(npc, eFullRate, metres) || !npc.g_Alive())
		return false;
	if (Device.vCameraPosition.distance_to_sqr(npc.Position()) > _sqr(metres) || !npc.memory().enemy().selected())
		return false;
	Used(eFullRate);
	return true;
}

// In a script animation the round goes where the gun points (see ClipAim). While that is far off his aim, the ground in front
// of a man who ducks for example, the burst waits instead of firing.
bool HoldShot(CObject* owner, const Fvector& direction)
{
	if (!On() || !owner)
		return false;
	CGameObject* object = smart_cast<CGameObject*>(owner);
	CAI_Stalker* npc = object ? object->cast_stalker() : nullptr;
	float degrees;
	if (!npc || !Get(*npc, eHoldShot, degrees) || !ClipPlays(*npc) || !Fights(*npc))
		return false;
	MonsterSpace::SBoneRotation const& head = npc->movement().m_head;
	Fvector aim;
	aim.setHP(-head.current.yaw, -head.current.pitch);
	Values& values = npc->slopray_ai_values();
	if (Fvector(direction).normalize_safe().dotproduct(aim) >= _cos(deg2rad(degrees)))
	{
		values.held_since = 0;
		return false;
	}
	u32 const now = Device.dwTimeGlobal;
	if (!values.held_since || now - values.held_last > 500)
	{
		values.held_since = now;
		Used(eHoldShot);
	}
	values.held_last = now;
	return true;
}

void ApplyOrder(CAI_Stalker& npc)
{
	if (!OrderRuns(npc))
		return;
	Order const& order = npc.slopray_ai_values().order;
	stalker_movement_manager_smart_cover& movement = npc.movement();

	if (order.mental >= 0 && int(movement.target_mental_state()) != order.mental)
	{
		// the engine knows no crouched man without danger
		if (order.mental == MonsterSpace::eMentalStateFree && order.body < 0 &&
			movement.target_body_state() == MonsterSpace::eBodyStateCrouch)
			movement.set_mental_state(MonsterSpace::eMentalStateDanger);
		else
		{
			if (order.body == MonsterSpace::eBodyStateStand)
				movement.set_body_state(MonsterSpace::eBodyStateStand);
			movement.set_mental_state(MonsterSpace::EMentalState(order.mental));
		}
		Kept(eKeptMental);
	}
	if (order.body >= 0 && int(movement.target_body_state()) != order.body)
	{
		if (order.body == MonsterSpace::eBodyStateCrouch && movement.target_mental_state() == MonsterSpace::eMentalStateFree)
			movement.set_mental_state(MonsterSpace::eMentalStateDanger);
		movement.set_body_state(MonsterSpace::EBodyState(order.body));
		Kept(eKeptBody);
	}
	if (order.movement >= 0 && int(movement.target_movement_type()) != order.movement)
	{
		movement.set_movement_type(MonsterSpace::EMovementType(order.movement));
		Kept(eKeptMovement);
	}
	if (order.way != u32(-1) && ai().level_graph().valid_vertex_id(order.way) &&
		movement.restrictions().accessible(order.way))
	{
		// a place that somebody left there wins over the vertex, so it goes too
		bool const other = movement.level_dest_vertex_id() != order.way || movement.target_params().desired_position() ||
			movement.target_params().m_path_type != MovementManager::ePathTypeLevelPath;
		if (other)
		{
			movement.set_path_type(MovementManager::ePathTypeLevelPath);
			movement.set_desired_position(nullptr);
			movement.set_desired_direction(nullptr);
			movement.set_level_dest_vertex(order.way);
			Kept(eKeptWay);
		}
	}
	ApplyOrderLook(npc);
}

void ApplyOrderLook(CAI_Stalker& npc)
{
	if (!On() || npc.slopray_ai_values().order.look == eLookFree || !OrderRuns(npc))
		return;
	Order const& order = npc.slopray_ai_values().order;
	CSightAction const action = order.look == eLookWay
		? CSightAction(SightManager::eSightTypePathDirection, true, false)
		: CSightAction(SightManager::eSightTypePosition, order.at, true);
	// not current_action(): there is none between setup() and the next update()
	CSightManager const& sight = npc.sight();
	if (sight.actions().size() == 1 && *(*sight.actions().begin()).second == action)
		return;
	npc.sight().setup(action);
	Kept(eKeptLook);
}

// Lua.
namespace
{
u32 lua_version() { return kVersion; }
LPCSTR lua_name() { return "DX11 Slop-Ray AI Fork"; }
bool lua_has(LPCSTR name) { return Find(name) >= 0; }
bool lua_enabled() { return g_on; }

void lua_enable(bool value)
{
	if (g_on != value)
		Msg("- [Slop-Ray AI] the AI part of the exe is %s", value ? "ON" : "OFF");
	g_on = value;
}

bool lua_set_all(LPCSTR name, float number) { return Store(s_all, name, number); }
void lua_clear_all(LPCSTR name) { Forget(s_all, name); }

bool lua_set(CScriptGameObject* object, LPCSTR name, float number)
{
	CAI_Stalker* npc = Stalker(object);
	return npc && Store(npc->slopray_ai_values(), name, number);
}

void lua_clear(CScriptGameObject* object, LPCSTR name)
{
	if (CAI_Stalker* npc = Stalker(object))
		Forget(npc->slopray_ai_values(), name);
}

void lua_clear_npc(CScriptGameObject* object)
{
	if (CAI_Stalker* npc = Stalker(object))
		npc->slopray_ai_values() = Values();
}

bool lua_order(CScriptGameObject* object, u32 ms)
{
	CAI_Stalker* npc = Stalker(object);
	if (!On() || !npc || !CanObey(*npc))
		return false;
	Order order;
	order.till = Device.dwTimeGlobal + _min(ms, kOrderMax);
	npc->slopray_ai_values().order = order;
	return true;
}

bool lua_order_way(CScriptGameObject* object, u32 vertex)
{
	CAI_Stalker* npc = Stalker(object);
	if (!npc || !ai().level_graph().valid_vertex_id(vertex) || !npc->movement().restrictions().accessible(vertex))
		return false;
	npc->slopray_ai_values().order.way = vertex;
	return true;
}

void lua_order_gait(CScriptGameObject* object, int movement, int body, int mental)
{
	CAI_Stalker* npc = Stalker(object);
	if (!npc)
		return;
	Order& order = npc->slopray_ai_values().order;
	order.movement = movement >= 0 && movement <= int(MonsterSpace::eMovementTypeStand) ? movement : -1;
	order.body = body >= 0 && body <= int(MonsterSpace::eBodyStateStand) ? body : -1;
	order.mental = mental >= 0 && mental <= int(MonsterSpace::eMentalStatePanic) ? mental : -1;
	if (order.body == int(MonsterSpace::eBodyStateCrouch) && order.mental == int(MonsterSpace::eMentalStateFree))
		order.mental = int(MonsterSpace::eMentalStateDanger);
}

void lua_order_look_way(CScriptGameObject* object)
{
	if (CAI_Stalker* npc = Stalker(object))
		npc->slopray_ai_values().order.look = eLookWay;
}

bool lua_order_look_at(CScriptGameObject* object, const Fvector& point)
{
	CAI_Stalker* npc = Stalker(object);
	if (!npc || !_valid(point))
		return false;
	npc->slopray_ai_values().order.at = point;
	npc->slopray_ai_values().order.look = eLookAt;
	return true;
}

void lua_order_off(CScriptGameObject* object)
{
	if (CAI_Stalker* npc = Stalker(object))
		npc->slopray_ai_values().order = Order();
}

bool lua_order_on(CScriptGameObject* object)
{
	CAI_Stalker* npc = Stalker(object);
	return npc && OrderRuns(*npc);
}

u32 lua_order_kept(LPCSTR what)
{
	for (u32 i = 0; what && i < eKeptCount; ++i)
		if (!xr_strcmp(kKept[i], what))
			return s_kept[i].load(std::memory_order_relaxed);
	return 0;
}

u32 lua_held(CScriptGameObject* object)
{
	CAI_Stalker* npc = Stalker(object);
	if (!npc)
		return 0;
	Values const& values = npc->slopray_ai_values();
	return values.held_since && Device.dwTimeGlobal - values.held_last < 300 ? Device.dwTimeGlobal - values.held_since + 1 : 0;
}

float lua_get(CScriptGameObject* object, LPCSTR name)
{
	CAI_Stalker* npc = Stalker(object);
	int const id = Find(name);
	float number;
	return npc && id >= 0 && Get(*npc, EValue(id), number) ? number : -1.f;
}

bool lua_set_throw_point(CScriptGameObject* object, const Fvector& point)
{
	CAI_Stalker* npc = Stalker(object);
	if (!npc || !_valid(point))
		return false;
	npc->slopray_ai_values().throw_point = point;
	npc->slopray_ai_values().has_throw_point = true;
	return true;
}

void lua_clear_throw_point(CScriptGameObject* object)
{
	if (CAI_Stalker* npc = Stalker(object))
		npc->slopray_ai_values().has_throw_point = false;
}

u32 lua_used(LPCSTR name)
{
	int const id = Find(name);
	return id >= 0 ? s_used[id].load(std::memory_order_relaxed) : 0;
}
} // namespace

void script_register(lua_State* L)
{
	using namespace ::luabind;
	module(L, "slopray_ai")
	[
		def("version", &lua_version),
		def("name", &lua_name),
		def("has", &lua_has),
		def("enable", &lua_enable),
		def("enabled", &lua_enabled),
		def("set_all", &lua_set_all),
		def("clear_all", &lua_clear_all),
		def("set", &lua_set),
		def("clear", &lua_clear),
		def("clear_npc", &lua_clear_npc),
		def("get", &lua_get),
		def("set_throw_point", &lua_set_throw_point),
		def("clear_throw_point", &lua_clear_throw_point),
		def("used", &lua_used),
		def("order", &lua_order),
		def("order_way", &lua_order_way),
		def("order_gait", &lua_order_gait),
		def("order_look_way", &lua_order_look_way),
		def("order_look_at", &lua_order_look_at),
		def("order_off", &lua_order_off),
		def("order_on", &lua_order_on),
		def("order_kept", &lua_order_kept),
		def("held", &lua_held)
	];
}
} // namespace SlopRayAI

// A gun farther than 30 m from the camera is updated at the slow object rate: he fires, reloads and raises it slowly.
BOOL CWeapon::AlwaysTheCrow()
{
	if (SlopRayAI::On())
	{
		CGameObject* owner = smart_cast<CGameObject*>(H_Parent());
		CAI_Stalker* npc = owner ? owner->cast_stalker() : nullptr;
		if (npc && npc->inventory().ActiveItem() == this && SlopRayAI::FullRate(*npc))
			return TRUE;
	}
	return inherited::AlwaysTheCrow();
}
