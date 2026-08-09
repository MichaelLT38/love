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

#ifndef LOVE_GRAPHICS_VULKAN_ACCELERATION_STRUCTURE_H
#define LOVE_GRAPHICS_VULKAN_ACCELERATION_STRUCTURE_H

#include "graphics/AccelerationStructure.h"
#include "VulkanWrapper.h"

#include <vector>

namespace love
{
namespace graphics
{
namespace vulkan
{

class Graphics;

class AccelerationStructure final : public love::graphics::AccelerationStructure
{
public:

	// Bottom level: triangles.
	AccelerationStructure(Graphics *gfx, const Settings &settings,
		const std::vector<Geometry> &geometries);

	// Top level: instances.
	AccelerationStructure(Graphics *gfx, const Settings &settings,
		const std::vector<Instance> &instances);

	virtual ~AccelerationStructure();

	ptrdiff_t getHandle() const override { return (ptrdiff_t) handle; }
	size_t getSize() const override { return structureSize; }

	VkAccelerationStructureKHR getVkHandle() const { return handle; }
	VkDeviceAddress getDeviceAddress() const { return deviceAddress; }

private:

	struct OwnedBuffer
	{
		VkBuffer buffer = VK_NULL_HANDLE;
		VmaAllocation allocation = VK_NULL_HANDLE;
		VkDeviceAddress address = 0;
		void *mapped = nullptr;
	};

	bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible,
		OwnedBuffer &out);

	// Common tail of both constructors: size the structure, allocate its
	// storage and a scratch buffer, create it, and record the build. Split out
	// because bottom and top level differ ONLY in how the geometry description
	// is assembled -- everything from the size query onward is identical, and
	// two copies of it is two places for a scratch buffer to be forgotten.
	void buildFrom(VkAccelerationStructureBuildGeometryInfoKHR &buildInfo,
		uint32_t primitiveCount);

	void destroy();

	Graphics *vgfx = nullptr;

	VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
	VkDeviceAddress deviceAddress = 0;
	size_t structureSize = 0;

	OwnedBuffer storage;
	OwnedBuffer scratch;
	// Top level only: the instance array the build reads. Kept alive for the
	// object's lifetime rather than freed after the build, because a refit
	// reads it again and freeing it is the kind of thing that works until the
	// first time anything moves.
	OwnedBuffer instanceBuffer;

}; // AccelerationStructure

} // vulkan
} // graphics
} // love

#endif // LOVE_GRAPHICS_VULKAN_ACCELERATION_STRUCTURE_H
