// THROWAWAY SPIKE. See RTSpike.h for why this exists and why it is raw Vulkan.

#include "RTSpike.h"
#include "Graphics.h"
#include "AccelerationStructure.h"
#include "graphics/Buffer.h"
#include "graphics/Shader.h"
#include "data/ByteData.h"
#include "common/Exception.h"

#include "libraries/glslang/glslang/Public/ShaderLang.h"
#include "libraries/glslang/glslang/Public/ResourceLimits.h"
#include "libraries/glslang/SPIRV/GlslangToSpv.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace love
{
namespace graphics
{
namespace vulkan
{

#define SPIKE_CHECK(expr, what) \
	do { VkResult r_ = (expr); if (r_ != VK_SUCCESS) { \
		::printf("[rt-spike] FAILED %s (VkResult %d)\n", what, (int)r_); return false; } } while (0)

namespace
{

struct Buf
{
	VkBuffer buffer = VK_NULL_HANDLE;
	VmaAllocation allocation = VK_NULL_HANDLE;
	VkDeviceAddress address = 0;
};

struct Spike
{
	Graphics *gfx = nullptr;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t queueFamilyIndex = 0;
	VmaAllocator allocator = VK_NULL_HANDLE;

	VkCommandPool cmdPool = VK_NULL_HANDLE;

	std::vector<Buf> buffers;

	// Owned by the AccelerationStructure object now; held only to bind it.
	VkAccelerationStructureKHR tlasHandle = VK_NULL_HANDLE;

	VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
	VkDescriptorPool descPool = VK_NULL_HANDLE;
	VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkShaderModule shaderModule = VK_NULL_HANDLE;

	// Create a buffer and, when the usage asks for it, fetch its device address.
	// Acceleration structure builds address their inputs rather than binding
	// them, so almost everything here needs one.
	bool makeBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
		bool hostVisible, Buf &out, const void *initial = nullptr)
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
		VkResult r = vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
			&out.buffer, &out.allocation, &allocated);
		if (r != VK_SUCCESS)
		{
			::printf("[rt-spike] FAILED vmaCreateBuffer (VkResult %d)\n", (int)r);
			return false;
		}

		if (initial != nullptr && allocated.pMappedData != nullptr)
			memcpy(allocated.pMappedData, initial, (size_t)size);

		if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
		{
			VkBufferDeviceAddressInfo addressInfo{};
			addressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
			addressInfo.buffer = out.buffer;
			out.address = vkGetBufferDeviceAddress(device, &addressInfo);
		}

		buffers.push_back(out);
		return true;
	}

	// One-shot command buffer, submitted and waited on. A spike has no frame
	// loop to fold this work into, and an acceleration structure build has to
	// finish before anything may trace against it.
	bool runCommands(const std::function<void(VkCommandBuffer)> &record)
	{
		VkCommandBufferAllocateInfo allocInfo{};
		allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocInfo.commandPool = cmdPool;
		allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocInfo.commandBufferCount = 1;

		VkCommandBuffer cmd = VK_NULL_HANDLE;
		SPIKE_CHECK(vkAllocateCommandBuffers(device, &allocInfo, &cmd), "vkAllocateCommandBuffers");

		VkCommandBufferBeginInfo begin{};
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		SPIKE_CHECK(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");

		record(cmd);

		SPIKE_CHECK(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

		VkSubmitInfo submit{};
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1;
		submit.pCommandBuffers = &cmd;

		SPIKE_CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit");
		SPIKE_CHECK(vkQueueWaitIdle(queue), "vkQueueWaitIdle");

		vkFreeCommandBuffers(device, cmdPool, 1, &cmd);
		return true;
	}

	void destroy()
	{
		if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
		if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
		if (shaderModule) vkDestroyShaderModule(device, shaderModule, nullptr);
		if (descPool) vkDestroyDescriptorPool(device, descPool, nullptr);
		if (setLayout) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
		// The structures themselves are NOT destroyed here: they are refcounted
		// love objects now and their StrongRefs release them, which is the
		// lifecycle stage 2 exists to prove.
		for (auto &b : buffers)
			vmaDestroyBuffer(allocator, b.buffer, b.allocation);
		if (cmdPool) vkDestroyCommandPool(device, cmdPool, nullptr);
	}
};

// A single triangle in the z = 0 plane, spanning roughly x,y in [-1, 1].
// Deliberately asymmetric so a transposed transform or a swapped axis shows up
// as a miss rather than as a plausible hit.
const float TRIANGLE[3][3] = {
	{ -1.0f, -0.5f, 0.0f },
	{  1.0f, -0.5f, 0.0f },
	{  0.0f,  1.0f, 0.0f },
};

// Rays fired down -Z from z = +2, so a hit on the z = 0 triangle is at t = 2.
// The last one is aimed outside the triangle and must MISS -- a spike that only
// tests hits cannot tell a working ray query from one that reports hit for
// everything.
struct Spike;
bool runShaderPath(Spike &s, love::graphics::AccelerationStructure *tlas);

struct RayCase { float ox, oy; const char *what; bool expectHit; };
const RayCase RAY_CASES[] = {
	{  0.0f,  0.0f, "centre",              true  },
	{ -0.8f, -0.4f, "near the left vertex", true  },
	{  0.0f,  0.9f, "near the apex",        true  },
	{  0.0f, -2.0f, "below the triangle",   false },
	{  3.0f,  0.0f, "far to the right",     false },
};
const int NUM_RAYS = 5;

// GL_EXT_ray_query in an ordinary compute shader. No ray tracing pipeline, no
// shader binding table, no new shader stages -- this is the whole reason the
// query subset is the tractable one for an engine like LOVE.
const char *RAY_QUERY_GLSL = R"(
#version 460
#extension GL_EXT_ray_query : require

layout(local_size_x = 1) in;

layout(set = 0, binding = 0) uniform accelerationStructureEXT topLevel;
layout(set = 0, binding = 1, std430) buffer Results { float hits[]; };
layout(set = 0, binding = 2, std430) readonly buffer Origins { vec4 origins[]; };

void main()
{
    uint i = gl_GlobalInvocationID.x;

    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, topLevel, gl_RayFlagsOpaqueEXT, 0xFF,
                          origins[i].xyz, 0.001, vec3(0.0, 0.0, -1.0), 100.0);

    while (rayQueryProceedEXT(rq)) { }

    if (rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        hits[i] = rayQueryGetIntersectionTEXT(rq, true);
    else
        hits[i] = -1.0;
}
)";

bool compileRayQueryShader(std::vector<unsigned int> &spirv, std::string &log)
{
	// The same client/target LOVE's own Vulkan shaders use. If ray query needed
	// something stricter than this, that would itself be a finding -- it would
	// mean the feature could not ride LOVE's existing shader path.
	glslang::TShader shader(EShLangCompute);
	const char *sources[] = { RAY_QUERY_GLSL };
	shader.setStrings(sources, 1);
	shader.setEnvInput(glslang::EShSourceGlsl, EShLangCompute, glslang::EShClientVulkan, 460);
	shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
	shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_4);

	if (!shader.parse(GetDefaultResources(), 460, false, EShMsgDefault))
	{
		log = std::string("parse: ") + shader.getInfoLog();
		return false;
	}

	glslang::TProgram program;
	program.addShader(&shader);
	if (!program.link(EShMsgDefault))
	{
		log = std::string("link: ") + program.getInfoLog();
		return false;
	}

	glslang::SpvOptions options;
	options.validate = true;
	spv::SpvBuildLogger logger;
	glslang::GlslangToSpv(*program.getIntermediate(EShLangCompute), spirv, &logger, &options);

	log = logger.getAllMessages();
	return !spirv.empty();
}

bool runSpike(Spike &s)
{
	// ---------------------------------------------------------------- pool --
	VkCommandPoolCreateInfo poolInfo{};
	poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	poolInfo.queueFamilyIndex = s.queueFamilyIndex;
	poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	SPIKE_CHECK(vkCreateCommandPool(s.device, &poolInfo, nullptr, &s.cmdPool), "vkCreateCommandPool");

	// ------------------------------------------- BLAS and TLAS, stage 2 API --
	//
	// Through love::graphics::Buffer and love::graphics::AccelerationStructure
	// rather than raw Vulkan, which is the point of running this again: the
	// vertex buffer is an ordinary buffer any game could have made, so if the
	// same five rays still land where they did with hand-rolled Vulkan, both
	// the device-address flag on Buffer and the whole AccelerationStructure
	// lifecycle are correct.
	using love::graphics::AccelerationStructure;

	love::graphics::Buffer::Settings vertexSettings(BUFFERUSAGEFLAG_VERTEX, BUFFERDATAUSAGE_STATIC);
	StrongRef<love::graphics::Buffer> vertexBuffer;
	StrongRef<AccelerationStructure> blas;
	StrongRef<AccelerationStructure> tlas;

	try
	{
		// The vector form, not the DataFormat convenience overload: the latter
		// lives on the base Graphics and is HIDDEN by vulkan::Graphics
		// redeclaring newBuffer, which is ordinary C++ name hiding and not
		// something this file should work around with a cast.
		//
		// bindingLocation 0, and it is REQUIRED here: a buffer with vertex
		// usage validates that every attribute has a location in [0, 30), and
		// the declaration's default is -1. Deliberately made a vertex buffer
		// rather than a storage one so this exercises the case a real caller
		// hits -- tracing geometry they already draw.
		std::vector<love::graphics::Buffer::DataDeclaration> vertexFormat = {
			{ "Position", DATAFORMAT_FLOAT_VEC3, 0, 0 }
		};
		vertexBuffer.set(s.gfx->newBuffer(vertexSettings, vertexFormat,
			TRIANGLE, sizeof(TRIANGLE), 3), Acquire::NORETAIN);

		AccelerationStructure::Geometry geometry;
		geometry.vertexBuffer = vertexBuffer.get();
		geometry.vertexStride = sizeof(float) * 3;
		geometry.vertexCount = 3;

		AccelerationStructure::Settings blasSettings;
		blasSettings.level = AccelerationStructure::LEVEL_BOTTOM;
		blas.set(s.gfx->newAccelerationStructure(blasSettings, { geometry }), Acquire::NORETAIN);
		::printf("[rt-spike] BLAS built, %llu B\n", (unsigned long long)blas->getSize());

		AccelerationStructure::Instance instance;
		instance.structure = blas.get();   // identity transform by default

		AccelerationStructure::Settings tlasSettings;
		tlasSettings.level = AccelerationStructure::LEVEL_TOP;
		tlas.set(s.gfx->newAccelerationStructure(tlasSettings, { instance }), Acquire::NORETAIN);
		::printf("[rt-spike] TLAS built, %llu B\n", (unsigned long long)tlas->getSize());
	}
	catch (love::Exception &e)
	{
		::printf("[rt-spike] FAILED building acceleration structures: %s\n", e.what());
		return false;
	}

	// The builds were RECORDED into love's transfer command buffer, not
	// submitted. Nothing may trace against a structure that has not actually
	// been built yet, and submission order alone does not guarantee that.
	//
	// SUBMIT_RESTART, not SUBMIT_NOPRESENT. NOPRESENT submits and leaves the
	// frame NOT recording -- love always follows it with beginSwapChainFrame()
	// for exactly that reason. Using it here handed control back with a dead
	// frame, and the process died of an access violation after the spike had
	// already printed PASS. RESTART submits and starts recording again, which
	// is the only one of the three that is safe to call from the middle of
	// somebody else's frame.
	s.gfx->submitGpuCommands(SUBMIT_RESTART);
	vkDeviceWaitIdle(s.device);

	s.tlasHandle = ((vulkan::AccelerationStructure *) tlas.get())->getVkHandle();

	// ------------------------------------------------------------- shader --
	std::vector<unsigned int> spirv;
	std::string shaderLog;
	if (!compileRayQueryShader(spirv, shaderLog))
	{
		::printf("[rt-spike] FAILED to compile GL_EXT_ray_query shader:\n%s\n", shaderLog.c_str());
		return false;
	}
	::printf("[rt-spike] ray query shader compiled, %u SPIR-V words\n", (unsigned)spirv.size());

	VkShaderModuleCreateInfo moduleInfo{};
	moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	moduleInfo.codeSize = spirv.size() * sizeof(unsigned int);
	moduleInfo.pCode = spirv.data();
	SPIKE_CHECK(vkCreateShaderModule(s.device, &moduleInfo, nullptr, &s.shaderModule), "vkCreateShaderModule");

	// -------------------------------------------------------- descriptors --
	VkDescriptorSetLayoutBinding bindings[3]{};
	bindings[0].binding = 0;
	bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	bindings[0].descriptorCount = 1;
	bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	bindings[1].binding = 1;
	bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[1].descriptorCount = 1;
	bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	bindings[2].binding = 2;
	bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	bindings[2].descriptorCount = 1;
	bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

	VkDescriptorSetLayoutCreateInfo layoutInfo{};
	layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	layoutInfo.bindingCount = 3;
	layoutInfo.pBindings = bindings;
	SPIKE_CHECK(vkCreateDescriptorSetLayout(s.device, &layoutInfo, nullptr, &s.setLayout),
		"vkCreateDescriptorSetLayout");

	VkDescriptorPoolSize poolSizes[2]{};
	poolSizes[0].type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
	poolSizes[0].descriptorCount = 1;
	poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	poolSizes[1].descriptorCount = 2;

	VkDescriptorPoolCreateInfo descPoolInfo{};
	descPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	descPoolInfo.maxSets = 1;
	descPoolInfo.poolSizeCount = 2;
	descPoolInfo.pPoolSizes = poolSizes;
	SPIKE_CHECK(vkCreateDescriptorPool(s.device, &descPoolInfo, nullptr, &s.descPool), "vkCreateDescriptorPool");

	VkDescriptorSetAllocateInfo setAlloc{};
	setAlloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	setAlloc.descriptorPool = s.descPool;
	setAlloc.descriptorSetCount = 1;
	setAlloc.pSetLayouts = &s.setLayout;
	VkDescriptorSet descSet = VK_NULL_HANDLE;
	SPIKE_CHECK(vkAllocateDescriptorSets(s.device, &setAlloc, &descSet), "vkAllocateDescriptorSets");

	// Ray origins, and the result buffer.
	float origins[NUM_RAYS * 4];
	for (int i = 0; i < NUM_RAYS; i++)
	{
		origins[i * 4 + 0] = RAY_CASES[i].ox;
		origins[i * 4 + 1] = RAY_CASES[i].oy;
		origins[i * 4 + 2] = 2.0f;
		origins[i * 4 + 3] = 0.0f;
	}

	Buf originBuffer, resultBuffer;
	if (!s.makeBuffer(sizeof(origins), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, originBuffer, origins))
		return false;
	if (!s.makeBuffer(sizeof(float) * NUM_RAYS, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, resultBuffer))
		return false;

	VkWriteDescriptorSetAccelerationStructureKHR asWrite{};
	asWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
	asWrite.accelerationStructureCount = 1;
	asWrite.pAccelerationStructures = &s.tlasHandle;

	VkDescriptorBufferInfo resultInfo{ resultBuffer.buffer, 0, VK_WHOLE_SIZE };
	VkDescriptorBufferInfo originInfo{ originBuffer.buffer, 0, VK_WHOLE_SIZE };

	VkWriteDescriptorSet writes[3]{};
	// The acceleration structure rides in pNext, NOT pBufferInfo/pImageInfo.
	// That is the one place a new uniform type would not fit LOVE's existing
	// descriptor-write pattern without a branch.
	writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[0].pNext = &asWrite;
	writes[0].dstSet = descSet;
	writes[0].dstBinding = 0;
	writes[0].descriptorCount = 1;
	writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

	writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[1].dstSet = descSet;
	writes[1].dstBinding = 1;
	writes[1].descriptorCount = 1;
	writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[1].pBufferInfo = &resultInfo;

	writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	writes[2].dstSet = descSet;
	writes[2].dstBinding = 2;
	writes[2].descriptorCount = 1;
	writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	writes[2].pBufferInfo = &originInfo;

	vkUpdateDescriptorSets(s.device, 3, writes, 0, nullptr);

	// ------------------------------------------------------------ pipeline --
	VkPipelineLayoutCreateInfo pipeLayoutInfo{};
	pipeLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeLayoutInfo.setLayoutCount = 1;
	pipeLayoutInfo.pSetLayouts = &s.setLayout;
	SPIKE_CHECK(vkCreatePipelineLayout(s.device, &pipeLayoutInfo, nullptr, &s.pipelineLayout),
		"vkCreatePipelineLayout");

	VkComputePipelineCreateInfo pipeInfo{};
	pipeInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeInfo.stage.module = s.shaderModule;
	pipeInfo.stage.pName = "main";
	pipeInfo.layout = s.pipelineLayout;
	SPIKE_CHECK(vkCreateComputePipelines(s.device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &s.pipeline),
		"vkCreateComputePipelines");

	if (!s.runCommands([&](VkCommandBuffer cmd) {
		vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipeline);
		vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.pipelineLayout,
			0, 1, &descSet, 0, nullptr);
		vkCmdDispatch(cmd, NUM_RAYS, 1, 1);
	}))
		return false;

	// -------------------------------------------------------------- check --
	VmaAllocationInfo resultAlloc{};
	vmaGetAllocationInfo(s.allocator, resultBuffer.allocation, &resultAlloc);
	const float *hits = (const float *)resultAlloc.pMappedData;
	if (hits == nullptr)
	{
		::printf("[rt-spike] FAILED: result buffer is not host-mapped\n");
		return false;
	}

	bool allGood = true;
	for (int i = 0; i < NUM_RAYS; i++)
	{
		bool hit = hits[i] >= 0.0f;
		bool ok = (hit == RAY_CASES[i].expectHit)
			&& (!hit || (hits[i] > 1.99f && hits[i] < 2.01f));
		if (!ok) allGood = false;
		::printf("[rt-spike]   %-22s t = %8.4f  expected %-4s  %s\n",
			RAY_CASES[i].what, hits[i], RAY_CASES[i].expectHit ? "hit" : "miss",
			ok ? "OK" : "WRONG");
	}

	::printf("[rt-spike] %s\n", allGood
		? "PASS -- hardware ray query works through LOVE's Vulkan device"
		: "FAIL -- see the WRONG rows above");

	// ------------------------------------------- stage 3: the LOVE shader path --
	//
	// Everything above binds the structure through hand-written descriptors.
	// This does it through love's own Shader: an accelerationStructureEXT
	// uniform, reflected by glslang, bound by sendAccelerationStructures, and
	// dispatched by love. If the same five rays come back, the whole uniform
	// path works -- which is the only way to test it before there is a Lua API.
	allGood = runShaderPath(s, tlas.get()) && allGood;

	return allGood;
}

// love's own dialect: computemain rather than main, and buffer blocks love can
// reflect. The extension line has to come after the #version love prepends,
// which is why it sits at the top of the body rather than being injected.
const char *LOVE_RAY_QUERY_GLSL = R"(
#pragma language glsl4
#extension GL_EXT_ray_query : require

uniform accelerationStructureEXT topLevel;

buffer Results { float hits[]; };
buffer Origins { vec4 origins[]; };

layout(local_size_x = 1) in;

void computemain()
{
    uint i = gl_GlobalInvocationID.x;

    rayQueryEXT rq;
    rayQueryInitializeEXT(rq, topLevel, gl_RayFlagsOpaqueEXT, 0xFF,
                          origins[i].xyz, 0.001, vec3(0.0, 0.0, -1.0), 100.0);
    while (rayQueryProceedEXT(rq)) { }

    if (rayQueryGetIntersectionTypeEXT(rq, true) != gl_RayQueryCommittedIntersectionNoneEXT)
        hits[i] = rayQueryGetIntersectionTEXT(rq, true);
    else
        hits[i] = -1.0;
}
)";

bool runShaderPath(Spike &s, love::graphics::AccelerationStructure *tlas)
{
	// Fully qualified throughout, and NOT `using namespace love::graphics`.
	// Inside namespace vulkan an unqualified Shader or Buffer resolves to the
	// vulkan subclass, and then getUniformInfo(const char*) is hidden by the
	// subclass's getUniformInfo(BuiltinUniform) overload -- which fails as a
	// confusing conversion error rather than as a missing function.
	using love::graphics::Buffer;

	StrongRef<love::graphics::Shader> shader;
	StrongRef<Buffer> results;
	StrongRef<Buffer> origins;

	try
	{
		love::graphics::Shader::CompileOptions options;
		shader.set(s.gfx->newComputeShader(LOVE_RAY_QUERY_GLSL, options), Acquire::NORETAIN);
		::printf("[rt-spike] love shader with accelerationStructureEXT compiled\n");

		float originData[NUM_RAYS * 4];
		for (int i = 0; i < NUM_RAYS; i++)
		{
			originData[i * 4 + 0] = RAY_CASES[i].ox;
			originData[i * 4 + 1] = RAY_CASES[i].oy;
			originData[i * 4 + 2] = 2.0f;
			originData[i * 4 + 3] = 0.0f;
		}

		Buffer::Settings storageSettings(BUFFERUSAGEFLAG_SHADER_STORAGE, BUFFERDATAUSAGE_DYNAMIC);
		std::vector<Buffer::DataDeclaration> floatFormat = { { "hits", DATAFORMAT_FLOAT, 0 } };
		std::vector<Buffer::DataDeclaration> vec4Format = { { "origins", DATAFORMAT_FLOAT_VEC4, 0 } };

		results.set(s.gfx->newBuffer(storageSettings, floatFormat, nullptr,
			sizeof(float) * NUM_RAYS, NUM_RAYS), Acquire::NORETAIN);
		origins.set(s.gfx->newBuffer(storageSettings, vec4Format, originData,
			sizeof(originData), NUM_RAYS), Acquire::NORETAIN);

		const love::graphics::Shader::UniformInfo *asInfo = shader->getUniformInfo("topLevel");
		const love::graphics::Shader::UniformInfo *resInfo = shader->getUniformInfo("Results");
		const love::graphics::Shader::UniformInfo *oriInfo = shader->getUniformInfo("Origins");

		if (asInfo == nullptr)
		{
			::printf("[rt-spike] FAIL -- 'topLevel' was not reflected as a uniform\n");
			return false;
		}
		::printf("[rt-spike] reflected 'topLevel' as uniform type %d (expect %d)\n",
			(int)asInfo->baseType, (int)love::graphics::Shader::UNIFORM_ACCELERATIONSTRUCTURE);

		love::graphics::AccelerationStructure *structures[] = { tlas };
		shader->sendAccelerationStructures(asInfo, structures, 1);

		Buffer *resBuf[] = { results.get() };
		Buffer *oriBuf[] = { origins.get() };
		if (resInfo) shader->sendBuffers(resInfo, resBuf, 1);
		if (oriInfo) shader->sendBuffers(oriInfo, oriBuf, 1);

		s.gfx->dispatchThreadgroups(shader.get(), NUM_RAYS, 1, 1);
	}
	catch (love::Exception &e)
	{
		::printf("[rt-spike] BLOCKED -- love shader path: %s\n", e.what());
		::printf("[rt-spike]   This is the KNOWN stage 3 blocker, not a new fault.\n"
		         "[rt-spike]   ShaderStage validates under OpenGL semantics while the Vulkan\n"
		         "[rt-spike]   backend compiles under EShClientVulkan, so accelerationStructureEXT\n"
		         "[rt-spike]   is rejected before codegen sees it. See the note in ShaderStage.cpp.\n"
		         "[rt-spike]   Everything below the shader -- structures, buffers, descriptors --\n"
		         "[rt-spike]   is proven by the raw path above.\n");
		return false;
	}

	s.gfx->submitGpuCommands(SUBMIT_RESTART);
	vkDeviceWaitIdle(s.device);

	StrongRef<love::data::ByteData> readback;
	readback.set(s.gfx->readbackBuffer(results.get(), 0, sizeof(float) * NUM_RAYS, nullptr, 0), Acquire::NORETAIN);

	const float *hits = (const float *)readback->getData();
	bool ok = true;
	for (int i = 0; i < NUM_RAYS; i++)
	{
		bool hit = hits[i] >= 0.0f;
		bool good = (hit == RAY_CASES[i].expectHit)
			&& (!hit || (hits[i] > 1.99f && hits[i] < 2.01f));
		if (!good) ok = false;
		::printf("[rt-spike]   [shader] %-22s t = %8.4f  %s\n",
			RAY_CASES[i].what, hits[i], good ? "OK" : "WRONG");
	}

	::printf("[rt-spike] %s\n", ok
		? "PASS -- accelerationStructureEXT binds through love's Shader"
		: "FAIL -- love shader path returned wrong distances");
	return ok;
}

} // anonymous namespace

void runRayQuerySpike(Graphics *gfx, VkQueue queue, uint32_t queueFamilyIndex)
{
	// Unbuffered, because the first version of this crashed the process and
	// took every buffered line with it -- so the log said nothing at all about
	// how far it got. A spike that can crash needs its output to survive.
	setvbuf(stdout, nullptr, _IONBF, 0);

	::printf("[rt-spike] starting\n");

	Spike s;
	s.gfx = gfx;
	s.device = gfx->getDevice();
	s.queue = queue;
	s.queueFamilyIndex = queueFamilyIndex;
	s.allocator = gfx->getVmaAllocator();

	runSpike(s);

	vkDeviceWaitIdle(s.device);
	s.destroy();
	::printf("[rt-spike] done\n");
}

} // vulkan
} // graphics
} // love
