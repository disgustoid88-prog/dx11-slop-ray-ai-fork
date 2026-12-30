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
};
static_assert(sizeof(kValues) / sizeof(kValues[0]) == eValueCount, "kValues must follow EValue");

Values s_all; // set_all: for everybody without a value of his own
std::atomic<u32> s_used[eValueCount];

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
		def("used", &lua_used)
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
