#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace render {

// How long one step of waitForFence is, and so about how long a lost device
// can go unnoticed.
inline constexpr uint64_t kFenceStepNs = 100'000'000ULL;

// vkWaitForFences on one fence for up to `steps` steps. A device can be lost
// during a wait whose fence is then never signalled, and Mesa's drivers look
// for that only before and after a wait, not during it: one long wait would
// report the loss when its time is up. A fence that is signalled ends the wait
// at once, whatever the step.
inline VkResult waitForFence(VkDevice device, VkFence fence, uint64_t steps = UINT64_MAX)
{
    VkResult r = VK_TIMEOUT;
    for (uint64_t i = 0; i < steps && r == VK_TIMEOUT; ++i)
        r = vkWaitForFences(device, 1, &fence, VK_TRUE, kFenceStepNs);
    return r;
}

} // namespace render
