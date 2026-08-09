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

#include "AccelerationStructure.h"
#include "Graphics.h"
#include "Buffer.h"
#include "common/Exception.h"

#include <cstring>

namespace love
{
namespace graphics
{
namespace vulkan
{

static VkDeviceAddress bufferAddress(VkDevice device, VkBuffer buffer)
{
	VkBufferDeviceAddressInfo info{};
	info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
	info.buffer = buffer;
	return vkGetBufferDeviceAddress(device, &info);
}

bool AccelerationStructure::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
	bool hostVisible, OwnedBuffer &out)
{
	VkBufferCreateInfo bufferInfo{};
	bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bufferInfo.size = size;
	bufferInfo.usage = usage;
	bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	VmaAllocationCreateInfo allocInfo{};
	allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
	if (hostVisible)
		allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
			| VMA_ALLOCATION_CREATE_MAPPED_BIT;

	VmaAllocationInfo allocated{};
	VkResult result = vmaCreateBuffer(vgfx->getVmaAllocator(), &bufferInfo, &allocInfo,
		&out.buffer, &out.allocation, &allocated);
	if (result != VK_SUCCESS)
		return false;

	out.mapped = allocated.pMappedData;
	if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
		out.address = bufferAddress(vgfx->getDevice(), out.buffer);

	return true;
}

void AccelerationStructure::buildFrom(VkAccelerationStructureBuildGeometryInfoKHR &buildInfo,
	uint32_t primitiveCount)
{
	VkDevice device = vgfx->getDevice();

	VkAccelerationStructureBuildSizesInfoKHR sizes{};
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	vkGetAccelerationStructureBuildSizesKHR(device,
		VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, &primitiveCount, &sizes);

	structureSize = (size_t) sizes.accelerationStructureSize;

	if (!createBuffer(sizes.accelerationStructureSize,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, storage))
		throw love::Exception("Failed to allocate acceleration structure storage.");

	// The scratch buffer is build-time working memory. It is kept rather than
	// freed because a refit needs one again, and re-allocating a megabyte every
	// time something moves is the cost this whole structure exists to avoid.
	//
	// Its DEVICE ADDRESS -- not its size, and not its memory offset -- has to be
	// a multiple of minAccelerationStructureScratchOffsetAlignment. Nothing
	// enforces that for us: VMA aligns the allocation, not the address it
	// happens to land on. So over-allocate by the alignment and round the
	// address up inside the buffer. Getting this wrong is invisible without the
	// validation layers, because the build reads whatever is at the unaligned
	// address and produces a structure that is merely wrong.
	VkDeviceSize scratchAlign = vgfx->getMinAccelerationStructureScratchOffsetAlignment();
	if (scratchAlign == 0)
		scratchAlign = 1;

	if (!createBuffer(sizes.buildScratchSize + scratchAlign - 1,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, scratch))
		throw love::Exception("Failed to allocate acceleration structure scratch memory.");

	VkDeviceAddress scratchAddress = (scratch.address + scratchAlign - 1) & ~(VkDeviceAddress)(scratchAlign - 1);

	VkAccelerationStructureCreateInfoKHR createInfo{};
	createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	createInfo.buffer = storage.buffer;
	createInfo.size = sizes.accelerationStructureSize;
	createInfo.type = buildInfo.type;

	VkResult result = vkCreateAccelerationStructureKHR(device, &createInfo, nullptr, &handle);
	if (result != VK_SUCCESS)
		throw love::Exception("Failed to create acceleration structure: %s", Vulkan::getErrorString(result));

	buildInfo.dstAccelerationStructure = handle;
	buildInfo.scratchData.deviceAddress = scratchAddress;

	VkAccelerationStructureBuildRangeInfoKHR range{};
	range.primitiveCount = primitiveCount;
	const VkAccelerationStructureBuildRangeInfoKHR *ranges[] = { &range };

	VkCommandBuffer cmd = vgfx->getCommandBufferForDataTransfer();
	vkCmdBuildAccelerationStructuresKHR(cmd, 1, &buildInfo, ranges);

	// A top-level build READS the bottom-level structures, and a trace READS
	// whatever was built. Neither ordering is implied by submission order, so
	// the barrier is what makes this correct rather than merely usually correct.
	VkMemoryBarrier barrier{};
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
		| VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR
		| VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
		| VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		0, 1, &barrier, 0, nullptr, 0, nullptr);

	VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
	addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
	addressInfo.accelerationStructure = handle;
	deviceAddress = vkGetAccelerationStructureDeviceAddressKHR(device, &addressInfo);
}

AccelerationStructure::AccelerationStructure(Graphics *gfx, const Settings &settings,
	const std::vector<Geometry> &geometries)
	: love::graphics::AccelerationStructure(settings)
	, vgfx(gfx)
{
	if (settings.level != LEVEL_BOTTOM)
		throw love::Exception("Geometry may only be given to a bottom-level acceleration structure.");
	if (geometries.empty())
		throw love::Exception("A bottom-level acceleration structure needs at least one geometry.");

	VkDevice device = gfx->getDevice();

	std::vector<VkAccelerationStructureGeometryKHR> vkGeometries;
	vkGeometries.reserve(geometries.size());

	uint32_t totalPrimitives = 0;

	for (const Geometry &g : geometries)
	{
		if (g.vertexBuffer == nullptr)
			throw love::Exception("Acceleration structure geometry needs a vertex buffer.");

		auto vbuffer = (Buffer *) g.vertexBuffer;

		VkAccelerationStructureGeometryKHR geometry{};
		geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
		geometry.flags = g.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;

		auto &tri = geometry.geometry.triangles;
		tri.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
		tri.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
		tri.vertexData.deviceAddress =
			bufferAddress(device, (VkBuffer) vbuffer->getHandle()) + g.vertexOffset;
		tri.vertexStride = g.vertexStride;
		tri.maxVertex = (uint32_t) (g.vertexCount > 0 ? g.vertexCount - 1 : 0);

		uint32_t primitives = 0;

		if (g.indexBuffer != nullptr)
		{
			auto ibuffer = (Buffer *) g.indexBuffer;
			tri.indexType = g.indexType == INDEX_UINT32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
			tri.indexData.deviceAddress =
				bufferAddress(device, (VkBuffer) ibuffer->getHandle()) + g.indexOffset;
			primitives = (uint32_t) (g.indexCount / 3);
		}
		else
		{
			// No index buffer: vertices taken three at a time, which is what a
			// "triangles" Mesh already is.
			tri.indexType = VK_INDEX_TYPE_NONE_KHR;
			primitives = (uint32_t) (g.vertexCount / 3);
		}

		if (primitives == 0)
			throw love::Exception("Acceleration structure geometry has no complete triangles.");

		totalPrimitives += primitives;
		vkGeometries.push_back(geometry);
	}

	// Multiple geometries in one structure would each need their own primitive
	// count in the range array. Supporting exactly one keeps the build honest
	// until there is a caller that needs more, rather than shipping a loop that
	// has never run with a second element.
	if (vkGeometries.size() != 1)
		throw love::Exception("Only one geometry per bottom-level acceleration structure is supported.");

	VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
	buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	buildInfo.geometryCount = (uint32_t) vkGeometries.size();
	buildInfo.pGeometries = vkGeometries.data();

	buildFrom(buildInfo, totalPrimitives);
}

AccelerationStructure::AccelerationStructure(Graphics *gfx, const Settings &settings,
	const std::vector<Instance> &instances)
	: love::graphics::AccelerationStructure(settings)
	, vgfx(gfx)
{
	if (settings.level != LEVEL_TOP)
		throw love::Exception("Instances may only be given to a top-level acceleration structure.");
	if (instances.empty())
		throw love::Exception("A top-level acceleration structure needs at least one instance.");

	std::vector<VkAccelerationStructureInstanceKHR> vkInstances;
	vkInstances.reserve(instances.size());

	for (const Instance &inst : instances)
	{
		if (inst.structure == nullptr)
			throw love::Exception("Acceleration structure instance needs a bottom-level structure.");
		if (inst.structure->getLevel() != LEVEL_BOTTOM)
			throw love::Exception("An instance must reference a BOTTOM-level acceleration structure.");

		auto blas = (AccelerationStructure *) inst.structure;

		VkAccelerationStructureInstanceKHR vkInstance{};
		// Straight copy: love::AccelerationStructure::Instance already stores a
		// row-major 3x4 precisely so this is a memcpy and not a transpose
		// somebody has to get right twice.
		memcpy(&vkInstance.transform, inst.transform, sizeof(float) * 12);
		vkInstance.instanceCustomIndex = inst.customIndex & 0xFFFFFF;
		vkInstance.mask = inst.mask;
		vkInstance.instanceShaderBindingTableRecordOffset = 0;
		vkInstance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
		vkInstance.accelerationStructureReference = blas->getDeviceAddress();

		vkInstances.push_back(vkInstance);
	}

	VkDeviceSize instanceBytes = sizeof(VkAccelerationStructureInstanceKHR) * vkInstances.size();

	if (!createBuffer(instanceBytes,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true, instanceBuffer))
		throw love::Exception("Failed to allocate acceleration structure instance buffer.");

	if (instanceBuffer.mapped == nullptr)
		throw love::Exception("Acceleration structure instance buffer is not host-visible.");

	memcpy(instanceBuffer.mapped, vkInstances.data(), (size_t) instanceBytes);

	VkAccelerationStructureGeometryKHR geometry{};
	geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
	geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
	geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
	geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
	geometry.geometry.instances.arrayOfPointers = VK_FALSE;
	geometry.geometry.instances.data.deviceAddress = instanceBuffer.address;

	VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
	buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
	buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	buildInfo.geometryCount = 1;
	buildInfo.pGeometries = &geometry;

	buildFrom(buildInfo, (uint32_t) vkInstances.size());
}

void AccelerationStructure::destroy()
{
	// Called from unloadVolatile() and again from the destructor, so it has to
	// be idempotent -- and it must not queue an empty cleanup the second time,
	// because by then the queue may be gone.
	if (handle == VK_NULL_HANDLE && storage.buffer == VK_NULL_HANDLE
		&& scratch.buffer == VK_NULL_HANDLE && instanceBuffer.buffer == VK_NULL_HANDLE)
		return;

	VkDevice device = vgfx->getDevice();
	VmaAllocator allocator = vgfx->getVmaAllocator();

	VkAccelerationStructureKHR as = handle;
	OwnedBuffer s = storage, sc = scratch, ib = instanceBuffer;

	handle = VK_NULL_HANDLE;
	storage = OwnedBuffer();
	scratch = OwnedBuffer();
	instanceBuffer = OwnedBuffer();

	// Deferred, like every other Vulkan resource here: the structure may still
	// be referenced by command buffers that have not finished, and destroying
	// it now would be a use-after-free that only shows up under load.
	vgfx->queueCleanUp([device, allocator, as, s, sc, ib]() {
		if (as != VK_NULL_HANDLE)
			vkDestroyAccelerationStructureKHR(device, as, nullptr);
		if (s.buffer != VK_NULL_HANDLE)
			vmaDestroyBuffer(allocator, s.buffer, s.allocation);
		if (sc.buffer != VK_NULL_HANDLE)
			vmaDestroyBuffer(allocator, sc.buffer, sc.allocation);
		if (ib.buffer != VK_NULL_HANDLE)
			vmaDestroyBuffer(allocator, ib.buffer, ib.allocation);
	});
}

AccelerationStructure::~AccelerationStructure()
{
	destroy();
}

} // vulkan
} // graphics
} // love
