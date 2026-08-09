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

#pragma once

// LOVE
#include "common/runtime.h"
#include "AccelerationStructure.h"

namespace love
{
namespace graphics
{

AccelerationStructure *luax_checkaccelerationstructure(lua_State *L, int idx);

// Parses one top-level instance table: { structure | [1] = blas,
// transform = {12 numbers, row-major 3x4}, customindex = n, mask = n }.
// Shared by love.graphics.newAccelerationStructure and TopLevel:update.
void luax_checkasinstance(lua_State *L, int idx, AccelerationStructure::Instance &inst);

extern "C" int luaopen_accelerationstructure(lua_State *L);

} // graphics
} // love
