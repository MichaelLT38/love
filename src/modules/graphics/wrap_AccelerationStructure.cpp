/**
 * Copyright (c) 2006-2026 LOVE Development Team
 *
 * This software is provided 'as-is', without any express or implied
 * warranty.  In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *    claim that you wrote the original software. If you use this software
 *    in a product, an acknowledgment in the product documentation would be
 *    appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *    misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 **/

// LOVE
#include "wrap_AccelerationStructure.h"

namespace love
{
namespace graphics
{

AccelerationStructure *luax_checkaccelerationstructure(lua_State *L, int idx)
{
	return luax_checktype<AccelerationStructure>(L, idx);
}

int w_AccelerationStructure_getLevel(lua_State *L)
{
	AccelerationStructure *as = luax_checkaccelerationstructure(L, 1);
	const char *name = nullptr;
	if (!AccelerationStructure::getConstant(as->getLevel(), name))
		return luaL_error(L, "Unknown acceleration structure level.");
	lua_pushstring(L, name);
	return 1;
}

int w_AccelerationStructure_getSize(lua_State *L)
{
	AccelerationStructure *as = luax_checkaccelerationstructure(L, 1);
	lua_pushnumber(L, (lua_Number) as->getSize());
	return 1;
}

int w_AccelerationStructure_isUpdatable(lua_State *L)
{
	AccelerationStructure *as = luax_checkaccelerationstructure(L, 1);
	luax_pushboolean(L, as->isUpdatable());
	return 1;
}

void luax_checkasinstance(lua_State *L, int idx, AccelerationStructure::Instance &inst)
{
	luaL_checktype(L, idx, LUA_TTABLE);

	lua_getfield(L, idx, "structure");
	if (lua_isnoneornil(L, -1))
	{
		lua_pop(L, 1);
		lua_rawgeti(L, idx, 1);
	}
	inst.structure = luax_checkaccelerationstructure(L, -1);
	lua_pop(L, 1);

	if (inst.structure->getLevel() != AccelerationStructure::LEVEL_BOTTOM)
		luaL_error(L, "Top-level acceleration structure instances must reference bottom-level structures.");

	// Row-major 3x4, Vulkan's own layout. Passed straight through rather than
	// transposed from a love Transform, because a transposed transform renders
	// a plausible wrong answer instead of raising anything.
	lua_getfield(L, idx, "transform");
	if (!lua_isnoneornil(L, -1))
	{
		luaL_checktype(L, -1, LUA_TTABLE);
		int n = (int) luax_objlen(L, -1);
		if (n != 12)
			luaL_error(L, "Acceleration structure instance transform must have 12 numbers (row-major 3x4), got %d.", n);
		for (int i = 0; i < 12; i++)
		{
			lua_rawgeti(L, -1, i + 1);
			inst.transform[i] = (float) luaL_checknumber(L, -1);
			lua_pop(L, 1);
		}
	}
	lua_pop(L, 1);

	lua_getfield(L, idx, "customindex");
	inst.customIndex = (uint32) luaL_optinteger(L, -1, 0);
	lua_pop(L, 1);

	lua_getfield(L, idx, "mask");
	inst.mask = (uint8) luaL_optinteger(L, -1, 0xFF);
	lua_pop(L, 1);
}

// tlas:update{ instance, ... } refits a top level to moved instances;
// blas:update() refits a bottom level after its vertex buffer changed.
// Either form needs { updatable = true } at creation.
int w_AccelerationStructure_update(lua_State *L)
{
	AccelerationStructure *as = luax_checkaccelerationstructure(L, 1);

	if (as->getLevel() == AccelerationStructure::LEVEL_TOP)
	{
		luaL_checktype(L, 2, LUA_TTABLE);
		int count = (int) luax_objlen(L, 2);
		if (count <= 0)
			return luaL_error(L, "Acceleration structure update needs at least one instance.");

		std::vector<AccelerationStructure::Instance> instances((size_t) count);
		for (int i = 0; i < count; i++)
		{
			lua_rawgeti(L, 2, i + 1);
			luax_checkasinstance(L, lua_gettop(L), instances[i]);
			lua_pop(L, 1);
		}
		luax_catchexcept(L, [&]() { as->update(instances); });
	}
	else
	{
		luax_catchexcept(L, [&]() { as->refit(); });
	}

	return 0;
}

static const luaL_Reg w_AccelerationStructure_functions[] =
{
	{ "getLevel", w_AccelerationStructure_getLevel },
	{ "getSize", w_AccelerationStructure_getSize },
	{ "isUpdatable", w_AccelerationStructure_isUpdatable },
	{ "update", w_AccelerationStructure_update },
	{ 0, 0 }
};

extern "C" int luaopen_accelerationstructure(lua_State *L)
{
	return luax_register_type(L, &AccelerationStructure::type, w_AccelerationStructure_functions, nullptr);
}

} // graphics
} // love
