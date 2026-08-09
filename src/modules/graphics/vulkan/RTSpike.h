/**
 * THROWAWAY SPIKE -- not part of LOVE's API and not meant to survive.
 *
 * Stage 0 of adding hardware ray tracing (the ray QUERY subset). It exists to
 * answer three questions as cheaply as possible, before any design work is
 * committed to:
 *
 *   1. Does the acceleration-structure dependency chain actually resolve on a
 *      real device, or does VK_KHR_acceleration_structure drag in descriptor
 *      indexing requirements that force LOVE's device floor up?
 *   2. Will the bundled glslang compile GL_EXT_ray_query under the settings
 *      LOVE already uses -- Vulkan 1.2 client, SPIR-V 1.4, relaxed rules?
 *   3. Does a ray query against a hand-built BLAS/TLAS return correct hit
 *      distances?
 *
 * Everything here is raw Vulkan on purpose. Routing it through love::Buffer and
 * love::Shader would mean answering design questions -- how an acceleration
 * structure is owned, how a new uniform type is reflected -- before knowing
 * whether the feature works at all, which is the wrong order.
 *
 * Runs when LOVE_RT_SPIKE is set in the environment. Prints and returns.
 **/

#ifndef LOVE_GRAPHICS_VULKAN_RTSPIKE_H
#define LOVE_GRAPHICS_VULKAN_RTSPIKE_H

#include "VulkanWrapper.h"

namespace love
{
namespace graphics
{
namespace vulkan
{

class Graphics;

/**
 * Build a triangle BLAS + TLAS and trace rays at it from a compute shader.
 * Prints results. Never throws: a spike that takes the process down with it
 * tells you less than one that reports what failed.
 *
 * Since stage 2 this drives love::graphics::AccelerationStructure and a real
 * love Buffer rather than raw Vulkan, so it doubles as the regression test for
 * them -- if the same five rays still report the same five distances through
 * the object layer, the object layer works. Only the descriptor binding and
 * dispatch are still raw, because the shader-side uniform type is stage 3.
 **/
void runRayQuerySpike(Graphics *gfx, VkQueue queue, uint32_t queueFamilyIndex);

} // vulkan
} // graphics
} // love

#endif
