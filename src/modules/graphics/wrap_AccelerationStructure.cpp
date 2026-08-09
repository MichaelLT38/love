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

static const luaL_Reg w_AccelerationStructure_functions[] =
{
	{ "getLevel", w_AccelerationStructure_getLevel },
	{ "getSize", w_AccelerationStructure_getSize },
	{ 0, 0 }
};

extern "C" int luaopen_accelerationstructure(lua_State *L)
{
	return luax_register_type(L, &AccelerationStructure::type, w_AccelerationStructure_functions, nullptr);
}

} // graphics
} // love
