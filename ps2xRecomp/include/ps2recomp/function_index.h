#ifndef PS2RECOMP_FUNCTION_INDEX_H
#define PS2RECOMP_FUNCTION_INDEX_H

#include "types.h"
#include <algorithm>
#include <cstdint>
#include <vector>

namespace ps2recomp
{
    // Finds the function around an address without looking at all of them (a game has 100,000 and more, and every call and branch
    // out of a function asks). Made from a list that does not change while the index is used.
    class FunctionIndex
    {
    public:
        explicit FunctionIndex(const std::vector<Function> &functions)
        {
            m_sorted.reserve(functions.size());
            for (const Function &function : functions)
                m_sorted.push_back(&function);
            std::stable_sort(m_sorted.begin(), m_sorted.end(), [](const Function *a, const Function *b) { return a->start < b->start; });
            uint32_t maxEnd = 0u;
            m_maxEnd.reserve(m_sorted.size());
            for (const Function *function : m_sorted)
            {
                maxEnd = std::max(maxEnd, function->end);
                m_maxEnd.push_back(maxEnd);
            }
        }

        // Of the functions with start <= address < end that accept() takes, the one that starts last (of several with this start
        // the first in the list), or nullptr.
        template <typename Accept>
        const Function *find(uint32_t address, const Accept &accept) const
        {
            const auto after = std::upper_bound(m_sorted.begin(), m_sorted.end(), address,
                                                [](uint32_t a, const Function *function) { return a < function->start; });
            const Function *best = nullptr;
            for (size_t i = static_cast<size_t>(after - m_sorted.begin()); i-- > 0u && m_maxEnd[i] > address;)
            {
                const Function *function = m_sorted[i];
                if (best != nullptr && function->start != best->start)
                    break;
                if (address < function->end && accept(*function))
                    best = function;
            }
            return best;
        }

    private:
        std::vector<const Function *> m_sorted;
        std::vector<uint32_t> m_maxEnd; // of this one and all before it
    };
}

#endif // PS2RECOMP_FUNCTION_INDEX_H
