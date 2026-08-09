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

#include <algorithm>
#include <cstring>
#include <memory>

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
	const std::vector<uint32_t> &primitiveCounts)
{
	VkDevice device = vgfx->getDevice();

	// ALLOW_UPDATE is what makes a later refit legal, ALLOW_COMPACTION what
	// makes the compacted-size query legal; both cost build quality, so each
	// is asked for only when its feature was requested.
	buildFlags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	if (isUpdatable())
		buildFlags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
	if (wantCompact)
		buildFlags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
	buildInfo.flags = buildFlags;

	// Everything recordUpdate() needs to replay this build in UPDATE mode.
	savedType = buildInfo.type;
	savedGeometries.assign(buildInfo.pGeometries, buildInfo.pGeometries + buildInfo.geometryCount);
	savedPrimCounts = primitiveCounts;

	VkAccelerationStructureBuildSizesInfoKHR sizes{};
	sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
	vkGetAccelerationStructureBuildSizesKHR(device,
		VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &buildInfo, primitiveCounts.data(), &sizes);

	structureSize = (size_t) sizes.accelerationStructureSize;

	if (!createBuffer(sizes.accelerationStructureSize,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, storage))
		throw love::Exception("Failed to allocate acceleration structure storage.");

	// The scratch buffer is build-time working memory. An updatable structure
	// keeps it -- sized for whichever of build and update wants more -- so a
	// refit never allocates; a static structure's scratch is queued for
	// destruction the moment the build is recorded, further down.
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

	VkDeviceSize scratchSize = sizes.buildScratchSize;
	if (isUpdatable() && sizes.updateScratchSize > scratchSize)
		scratchSize = sizes.updateScratchSize;

	if (!createBuffer(scratchSize + scratchAlign - 1,
			VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, scratch))
		throw love::Exception("Failed to allocate acceleration structure scratch memory.");

	scratchAddress = (scratch.address + scratchAlign - 1) & ~(VkDeviceAddress)(scratchAlign - 1);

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

	std::vector<VkAccelerationStructureBuildRangeInfoKHR> rangeStorage(primitiveCounts.size());
	for (size_t i = 0; i < primitiveCounts.size(); i++)
	{
		rangeStorage[i] = VkAccelerationStructureBuildRangeInfoKHR{};
		rangeStorage[i].primitiveCount = primitiveCounts[i];
	}
	const VkAccelerationStructureBuildRangeInfoKHR *ranges[] = { rangeStorage.data() };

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

	// A static structure never builds again; its scratch can go as soon as
	// the recorded build has actually executed, which is what queueCleanUp
	// waits for. An updatable one keeps scratch for recordUpdate().
	if (!isUpdatable() && scratch.buffer != VK_NULL_HANDLE)
	{
		VmaAllocator allocator = vgfx->getVmaAllocator();
		OwnedBuffer sc = scratch;
		scratch = OwnedBuffer();
		scratchAddress = 0;
		vgfx->queueCleanUp([allocator, sc]() {
			vmaDestroyBuffer(allocator, sc.buffer, sc.allocation);
		});
	}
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
	if (settings.compact && settings.updatable)
		throw love::Exception("An acceleration structure cannot be both compact and updatable: compaction fixes the size a refit would need to change.");

	wantCompact = settings.compact;

	VkDevice device = gfx->getDevice();

	std::vector<VkAccelerationStructureGeometryKHR> vkGeometries;
	vkGeometries.reserve(geometries.size());

	std::vector<uint32_t> primCounts;
	primCounts.reserve(geometries.size());

	for (const Geometry &g : geometries)
	{
		if (g.vertexBuffer == nullptr)
			throw love::Exception("Acceleration structure geometry needs a vertex buffer.");

		auto vbuffer = (Buffer *) g.vertexBuffer;

		// The build -- and every refit -- reads these by device address, which
		// nothing else keeps alive.
		inputBuffers.emplace_back(g.vertexBuffer);
		if (g.indexBuffer != nullptr)
			inputBuffers.emplace_back(g.indexBuffer);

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

		primCounts.push_back(primitives);
		vkGeometries.push_back(geometry);
	}

	VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
	buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	buildInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
	buildInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
	buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
	buildInfo.geometryCount = (uint32_t) vkGeometries.size();
	buildInfo.pGeometries = vkGeometries.data();

	buildFrom(buildInfo, primCounts);

	if (wantCompact)
		compactNow();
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
	if (settings.compact)
		throw love::Exception("Compaction is for bottom-level acceleration structures; a top level is a handful of instances and has nothing to compact.");

	std::vector<VkAccelerationStructureInstanceKHR> vkInstances;
	vkInstances.reserve(instances.size());

	for (const Instance &inst : instances)
	{
		vkInstances.push_back(convertInstance(inst));
		// An instance is a pointer into the referenced structure's memory; the
		// reference keeps that memory meaning something.
		blasRefs.emplace_back(inst.structure);
	}

	VkDeviceSize instanceBytes = sizeof(VkAccelerationStructureInstanceKHR) * vkInstances.size();

	// TRANSFER_DST because update() rewrites this buffer with
	// vkCmdUpdateBuffer -- in the command stream, where it cannot race a
	// still-executing earlier build the way a host memcpy would.
	if (!createBuffer(instanceBytes,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
			| VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, instanceBuffer))
		throw love::Exception("Failed to allocate acceleration structure instance buffer.");

	if (instanceBuffer.mapped == nullptr)
		throw love::Exception("Acceleration structure instance buffer is not host-visible.");

	memcpy(instanceBuffer.mapped, vkInstances.data(), (size_t) instanceBytes);
	vmaFlushAllocation(gfx->getVmaAllocator(), instanceBuffer.allocation, 0, VK_WHOLE_SIZE);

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

	buildFrom(buildInfo, { (uint32_t) vkInstances.size() });
}

VkAccelerationStructureInstanceKHR AccelerationStructure::convertInstance(const Instance &inst)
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
	return vkInstance;
}

void AccelerationStructure::recordUpdate(const void *instanceData, VkDeviceSize instanceBytes)
{
	VkCommandBuffer cmd = vgfx->getCommandBufferForDataTransfer();

	// Everything happens in-queue, so three barriers carry the whole hazard
	// story:
	//
	//   A  earlier traces and builds finish READING (the instance buffer, the
	//      structure) before the transfer overwrites instance data
	//   B  the transfer's writes -- and any love Buffer:setArrayData transfer
	//      the caller just did for a refit -- are visible to the build, and
	//      earlier reads of the structure itself are done before the in-place
	//      update writes it
	//   C  the update's writes are visible to subsequent traces and builds
	//      (same barrier the initial build ends with)

	VkMemoryBarrier a{};
	a.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	a.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
	a.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(cmd,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR
		| VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
		| VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT,
		0, 1, &a, 0, nullptr, 0, nullptr);

	if (instanceData != nullptr && instanceBytes > 0)
	{
		// vkCmdUpdateBuffer takes at most 65536 bytes per call; chunk. The
		// data is consumed at record time, so no staging survives this loop.
		VkDeviceSize offset = 0;
		const uint8 *bytes = (const uint8 *) instanceData;
		while (offset < instanceBytes)
		{
			VkDeviceSize chunk = std::min(instanceBytes - offset, (VkDeviceSize) 65536);
			vkCmdUpdateBuffer(cmd, instanceBuffer.buffer, offset, chunk, bytes + offset);
			offset += chunk;
		}
	}

	VkMemoryBarrier b{};
	b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT
		| VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
		| VK_ACCESS_SHADER_READ_BIT;
	b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT
		| VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
		| VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	vkCmdPipelineBarrier(cmd,
		VK_PIPELINE_STAGE_TRANSFER_BIT
		| VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
		| VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
		| VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		0, 1, &b, 0, nullptr, 0, nullptr);

	VkAccelerationStructureBuildGeometryInfoKHR buildInfo{};
	buildInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
	buildInfo.type = savedType;
	buildInfo.flags = buildFlags;
	buildInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR;
	buildInfo.srcAccelerationStructure = handle;
	buildInfo.dstAccelerationStructure = handle;
	buildInfo.geometryCount = (uint32_t) savedGeometries.size();
	buildInfo.pGeometries = savedGeometries.data();
	buildInfo.scratchData.deviceAddress = scratchAddress;

	std::vector<VkAccelerationStructureBuildRangeInfoKHR> rangeStorage(savedPrimCounts.size());
	for (size_t i = 0; i < savedPrimCounts.size(); i++)
	{
		rangeStorage[i] = VkAccelerationStructureBuildRangeInfoKHR{};
		rangeStorage[i].primitiveCount = savedPrimCounts[i];
	}
	const VkAccelerationStructureBuildRangeInfoKHR *ranges[] = { rangeStorage.data() };

	vkCmdBuildAccelerationStructuresKHR(cmd, 1, &buildInfo, ranges);

	VkMemoryBarrier c{};
	c.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	c.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
	c.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
		| VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(cmd,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
		VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR
		| VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
		| VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
		0, 1, &c, 0, nullptr, 0, nullptr);
}

void AccelerationStructure::update(const std::vector<Instance> &instances)
{
	if (level != LEVEL_TOP)
		throw love::Exception("update(instances) is for top-level acceleration structures; a bottom level takes refit().");
	if (!isUpdatable())
		throw love::Exception("This acceleration structure was not created with updatable = true.");
	if (savedPrimCounts.empty() || (uint32_t) instances.size() != savedPrimCounts[0])
		throw love::Exception("An update cannot change the instance count: built with %u, given %u.",
			savedPrimCounts.empty() ? 0u : savedPrimCounts[0], (uint32_t) instances.size());

	std::vector<VkAccelerationStructureInstanceKHR> vkInstances;
	vkInstances.reserve(instances.size());
	std::vector<StrongRef<love::graphics::AccelerationStructure>> newRefs;
	newRefs.reserve(instances.size());

	for (const Instance &inst : instances)
	{
		vkInstances.push_back(convertInstance(inst));
		newRefs.emplace_back(inst.structure);
	}

	// Swapped only after every instance validated, so a bad call cannot drop
	// references the structure still needs. The old refs must outlive the
	// still-recorded commands that read the old instances -- park them in the
	// cleanup queue rather than releasing now. (shared_ptr because
	// queueCleanUp takes a std::function, which must stay copyable.)
	std::swap(blasRefs, newRefs);
	auto oldRefs = std::make_shared<std::vector<StrongRef<love::graphics::AccelerationStructure>>>(std::move(newRefs));
	vgfx->queueCleanUp([oldRefs]() {});

	recordUpdate(vkInstances.data(),
		sizeof(VkAccelerationStructureInstanceKHR) * vkInstances.size());
}

void AccelerationStructure::refit()
{
	if (level != LEVEL_BOTTOM)
		throw love::Exception("refit() is for bottom-level acceleration structures; a top level takes update(instances).");
	if (!isUpdatable())
		throw love::Exception("This acceleration structure was not created with updatable = true.");

	recordUpdate(nullptr, 0);
}

void AccelerationStructure::compactNow()
{
	VkDevice device = vgfx->getDevice();
	VmaAllocator allocator = vgfx->getVmaAllocator();

	VkQueryPoolCreateInfo qpInfo{};
	qpInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	qpInfo.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
	qpInfo.queryCount = 1;

	VkQueryPool pool = VK_NULL_HANDLE;
	if (vkCreateQueryPool(device, &qpInfo, nullptr, &pool) != VK_SUCCESS)
		return;   // compaction is an optimization; failing it is not an error

	// The size query and the barrier buildFrom already recorded both live in
	// the current command buffer, after the build.
	VkCommandBuffer cmd = vgfx->getCommandBufferForDataTransfer();
	vkCmdResetQueryPool(cmd, pool, 0, 1);
	vkCmdWriteAccelerationStructuresPropertiesKHR(cmd, 1, &handle,
		VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, pool, 0);

	// The compacted size only exists once the build has actually run, so this
	// is the one place the API stalls the queue -- at creation, where a load
	// hitch buys a smaller structure for the rest of the run.
	vgfx->submitGpuCommands(SUBMIT_RESTART);

	VkDeviceSize compacted = 0;
	VkResult qres = vkGetQueryPoolResults(device, pool, 0, 1,
		sizeof(compacted), &compacted, sizeof(compacted),
		VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
	vkDestroyQueryPool(device, pool, nullptr);

	if (qres != VK_SUCCESS || compacted == 0 || compacted >= structureSize)
		return;   // nothing to gain; keep the original

	OwnedBuffer newStorage;
	if (!createBuffer(compacted,
			VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR
			| VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, false, newStorage))
		return;

	VkAccelerationStructureCreateInfoKHR createInfo{};
	createInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
	createInfo.buffer = newStorage.buffer;
	createInfo.size = compacted;
	createInfo.type = savedType;

	VkAccelerationStructureKHR newHandle = VK_NULL_HANDLE;
	if (vkCreateAccelerationStructureKHR(device, &createInfo, nullptr, &newHandle) != VK_SUCCESS)
	{
		vmaDestroyBuffer(allocator, newStorage.buffer, newStorage.allocation);
		return;
	}

	// Recorded into the freshly restarted command buffer.
	cmd = vgfx->getCommandBufferForDataTransfer();

	VkCopyAccelerationStructureInfoKHR copy{};
	copy.sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR;
	copy.src = handle;
	copy.dst = newHandle;
	copy.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
	vkCmdCopyAccelerationStructureKHR(cmd, &copy);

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

	// The original is still the source of the copy just recorded, so it
	// retires through the deferred queue, not immediately.
	VkAccelerationStructureKHR oldHandle = handle;
	OwnedBuffer oldStorage = storage;
	vgfx->queueCleanUp([device, allocator, oldHandle, oldStorage]() {
		vkDestroyAccelerationStructureKHR(device, oldHandle, nullptr);
		vmaDestroyBuffer(allocator, oldStorage.buffer, oldStorage.allocation);
	});

	handle = newHandle;
	storage = newStorage;
	structureSize = (size_t) compacted;

	VkAccelerationStructureDeviceAddressInfoKHR addressInfo{};
	addressInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
	addressInfo.accelerationStructure = handle;
	deviceAddress = vkGetAccelerationStructureDeviceAddressKHR(device, &addressInfo);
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
