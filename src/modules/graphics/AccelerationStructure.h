/**
 * Copyright (c) 2006-2025 LOVE Development Team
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

#ifndef LOVE_GRAPHICS_ACCELERATION_STRUCTURE_H
#define LOVE_GRAPHICS_ACCELERATION_STRUCTURE_H

#include "common/Object.h"
#include "common/int.h"
#include "vertex.h"

#include <string>
#include <vector>

namespace love
{
namespace graphics
{

class Buffer;
class Graphics;

/**
 * A hardware ray tracing acceleration structure.
 *
 * TWO LEVELS, AND THEY ARE NOT INTERCHANGEABLE.
 *
 *   BOTTOM  Triangles. Built once from a vertex buffer (and optionally an index
 *           buffer) and then referenced, so a model that does not deform is
 *           built once for the lifetime of the level.
 *   TOP     Instances. Each names a bottom-level structure and a transform, so
 *           the same model in twelve places costs twelve instances rather than
 *           twelve copies of its triangles. This is the one that gets rebuilt
 *           when things move.
 *
 * BUILT FROM BUFFERS, NOT FROM A MESH, and that is deliberate. A Buffer already
 * carries explicit usage flags, which is where the device address an
 * acceleration structure build needs actually belongs. Accepting a Mesh would
 * be friendlier and can be added on top later -- but doing it first would mean
 * deciding what buffer flags every Mesh in every game pays for before knowing
 * what the build actually requires.
 *
 * RAY QUERY ONLY. This exists to be bound to a shader that traces against it
 * with rayQueryEXT from an ordinary compute or pixel shader. There is no ray
 * tracing pipeline, no shader binding table and no new shader stages, which is
 * what keeps the whole feature expressible in an engine shaped like this one.
 **/
class AccelerationStructure : public love::Object
{
public:

	static love::Type type;

	enum Level
	{
		LEVEL_BOTTOM,
		LEVEL_TOP,
		LEVEL_MAX_ENUM
	};

	/**
	 * One triangle geometry in a bottom-level structure.
	 *
	 * Positions are read as three 32-bit floats at `vertexStride` intervals
	 * from `vertexOffset`. The stride is given rather than inferred so a buffer
	 * of fat vertices -- position plus normal plus texcoord -- can be traced
	 * without being repacked into a positions-only copy.
	 */
	struct Geometry
	{
		Buffer *vertexBuffer = nullptr;
		size_t vertexOffset = 0;
		size_t vertexStride = 0;
		int vertexCount = 0;

		// Optional. With no index buffer the vertices are taken three at a
		// time, which is what a Mesh drawn as "triangles" already is.
		Buffer *indexBuffer = nullptr;
		size_t indexOffset = 0;
		IndexDataType indexType = INDEX_UINT16;
		int indexCount = 0;

		// Opaque geometry never runs an any-hit test, so a ray can stop at the
		// first thing it meets. Everything in a dungeon made of stone is
		// opaque; this is here for the case that is not.
		bool opaque = true;
	};

	/**
	 * One instance in a top-level structure.
	 *
	 * The transform is a ROW-major 3x4 -- Vulkan's own layout, not a GLSL mat4
	 * and not love's column-major Transform. It is stored in the layout the API
	 * wants so no backend has to guess which convention it was handed; a
	 * transposed transform produces a plausible-looking wrong answer rather
	 * than an error.
	 */
	struct Instance
	{
		AccelerationStructure *structure = nullptr;
		float transform[12] = { 1,0,0,0, 0,1,0,0, 0,0,1,0 };
		uint32 customIndex = 0;
		uint8 mask = 0xFF;
	};

	struct Settings
	{
		Level level = LEVEL_BOTTOM;

		// Updatable structures may be refit in place after they are built --
		// update() for a top level whose instances moved, refit() for a bottom
		// level whose vertex buffer contents changed. Costs retained scratch
		// memory and a slightly less optimal structure, so it is opt-in.
		bool updatable = false;

		// Compacted structures are rebuilt into the size they actually needed,
		// which is typically well under the conservative build-time estimate.
		// Bottom level only, incompatible with updatable, and it stalls the
		// queue once at creation -- a load-time cost for a lifetime of smaller
		// structures.
		bool compact = false;

		std::string debugName;
	};

	virtual ~AccelerationStructure();

	Level getLevel() const { return level; }
	bool isUpdatable() const { return updatable; }

	/**
	 * Refit a TOP-level structure to new instance data, in place. The instance
	 * count must match the count it was built with -- a refit rearranges what
	 * exists, it cannot add or remove. Requires Settings.updatable.
	 **/
	virtual void update(const std::vector<Instance> &instances) = 0;

	/**
	 * Refit a BOTTOM-level structure after the contents of its vertex (or
	 * index) buffer changed. Topology must be unchanged: same buffers, same
	 * counts, moved vertices. Any top-level structure referencing this one
	 * should be update()d or rebuilt afterwards, or its bounds go stale.
	 * Requires Settings.updatable.
	 **/
	virtual void refit() = 0;

	/**
	 * The backend handle. VkAccelerationStructureKHR on Vulkan.
	 */
	virtual ptrdiff_t getHandle() const = 0;

	/**
	 * Size of the built structure in bytes, for reporting. Zero before a build.
	 */
	virtual size_t getSize() const = 0;

	static bool getConstant(const char *in, Level &out);
	static bool getConstant(Level in, const char *&out);
	static std::vector<std::string> getConstants(Level);

protected:

	AccelerationStructure(const Settings &settings);

	Level level;
	bool updatable;

}; // AccelerationStructure

} // graphics
} // love

#endif // LOVE_GRAPHICS_ACCELERATION_STRUCTURE_H
