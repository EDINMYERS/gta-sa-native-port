#pragma once

#include <cstdint>

namespace ps2x::iop
{
    // For faults that may repeat thousands of times: a line for the 1st, 10th, 100th, 1000th... time.
    [[nodiscard]] constexpr bool countedLogDue(uint64_t count) noexcept
    {
        while (count >= 10u && count % 10u == 0u)
            count /= 10u;
        return count == 1u;
    }
}
