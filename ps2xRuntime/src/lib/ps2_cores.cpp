#include "ps2_cores.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <vector>

namespace
{
    constexpr size_t kRoles = 4u, kFewestCores = 8u;

    struct Core
    {
        uint32_t first = ~0u;      // lowest logical processor
        uint32_t speed = 0u;       // EfficiencyClass: higher is faster
        std::vector<ULONG> sets;   // CPU set ids of its logical processors
    };

    using GetSets = BOOL(WINAPI *)(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
    using SetProcessSets = BOOL(WINAPI *)(HANDLE, const ULONG *, ULONG);
    using SetThreadSets = BOOL(WINAPI *)(HANDLE, const ULONG *, ULONG);

    template <typename T>
    T api(const char *name)
    {
        return reinterpret_cast<T>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), name)));
    }

    struct Plan
    {
        bool on = false;
        std::vector<ULONG> sets[kRoles];
        SetThreadSets setThread = nullptr;
    };

    // Bytes of L3 behind each logical processor of group 0.
    std::map<uint32_t, uint32_t> cacheSizes()
    {
        std::map<uint32_t, uint32_t> sizes;
        DWORD bytes = 0u;
        GetLogicalProcessorInformationEx(RelationCache, nullptr, &bytes);
        std::vector<uint8_t> buffer(bytes);
        if (bytes == 0u || !GetLogicalProcessorInformationEx(RelationCache, reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()), &bytes))
            return sizes;
        for (DWORD at = 0u; at < bytes;)
        {
            const auto *info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *>(buffer.data() + at);
            if (info->Relationship == RelationCache && info->Cache.Level == 3u && info->Cache.GroupMask.Group == 0u)
                for (uint32_t n = 0u; n < 64u; ++n)
                    if ((info->Cache.GroupMask.Mask >> n) & 1u)
                        sizes[n] = info->Cache.CacheSize;
            at += std::max<DWORD>(info->Size, 1u);
        }
        return sizes;
    }

    Plan makePlan()
    {
        Plan plan;
        const char *e = std::getenv("PS2X_CORES");
        if (e && e[0] == '0')
            return plan;
        const auto getSets = api<GetSets>("GetSystemCpuSetInformation");
        const auto setProcess = api<SetProcessSets>("SetProcessDefaultCpuSets");
        plan.setThread = api<SetThreadSets>("SetThreadSelectedCpuSets");
        if (!getSets || !setProcess || !plan.setThread)
            return plan;
        // Someone chose the processors for this program (Task Manager, start /affinity): that stays.
        DWORD_PTR ours = 0u, all = 0u;
        if (!GetProcessAffinityMask(GetCurrentProcess(), &ours, &all) || ours == 0u || ours != all)
            return plan;

        ULONG bytes = 0u;
        getSets(nullptr, 0u, &bytes, GetCurrentProcess(), 0u);
        std::vector<uint8_t> buffer(bytes);
        if (bytes == 0u || !getSets(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()), bytes, &bytes, GetCurrentProcess(), 0u))
            return plan;
        std::map<uint32_t, std::map<uint32_t, Core>> caches; // L3 cache -> core
        std::vector<std::pair<uint32_t, ULONG>> every;       // core, set
        size_t cores = 0u;
        uint32_t fastest = 0u;
        for (ULONG at = 0u; at < bytes;)
        {
            const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(buffer.data() + at);
            if (info->Type == CpuSetInformation)
            {
                const auto &set = info->CpuSet;
                if (set.Group != 0u || (set.Allocated && !set.AllocatedToTargetProcess)) // a parked core only sleeps
                    return plan; // more than 64 processors, or some are not for us: leave it to Windows
                Core &core = caches[set.LastLevelCacheIndex][set.CoreIndex];
                cores += core.sets.empty() ? 1u : 0u;
                core.first = std::min<uint32_t>(core.first, set.LogicalProcessorIndex);
                core.speed = std::max<uint32_t>(core.speed, set.EfficiencyClass);
                core.sets.push_back(set.Id);
                fastest = std::max(fastest, core.speed);
                every.emplace_back(set.CoreIndex, set.Id);
            }
            at += std::max<ULONG>(info->Size, 1u);
        }
        if (cores < kFewestCores)
            return plan;

        // The group with the largest L3 that has four of the fastest cores; of equal ones the last, because Windows does more on the
        // first processors. In it the last four of those cores.
        const std::map<uint32_t, uint32_t> sizes = cacheSizes();
        std::vector<const Core *> chosen;
        std::vector<uint32_t> chosenIndex;
        uint32_t best = 0u;
        for (const auto &[cache, members] : caches)
        {
            std::vector<std::pair<uint32_t, const Core *>> fast;
            for (const auto &[index, core] : members)
                if (core.speed == fastest)
                    fast.emplace_back(index, &core);
            if (fast.size() < kRoles)
                continue;
            const auto size = sizes.find(fast.front().second->first);
            const uint32_t l3 = size != sizes.end() ? size->second : 0u;
            if (!chosen.empty() && l3 < best)
                continue;
            best = l3;
            std::sort(fast.begin(), fast.end(), [](const auto &x, const auto &y) { return x.second->first < y.second->first; });
            chosen.clear();
            chosenIndex.clear();
            for (size_t n = fast.size() - kRoles; n < fast.size(); ++n)
            {
                chosen.push_back(fast[n].second);
                chosenIndex.push_back(fast[n].first);
            }
        }
        if (chosen.size() != kRoles)
            return plan;
        std::vector<ULONG> rest;
        for (const auto &[core, set] : every)
            if (std::find(chosenIndex.begin(), chosenIndex.end(), core) == chosenIndex.end())
                rest.push_back(set);
        if (rest.empty() || !setProcess(GetCurrentProcess(), rest.data(), static_cast<ULONG>(rest.size())))
            return plan;
        for (size_t n = 0u; n < kRoles; ++n)
            plan.sets[n] = chosen[n]->sets;
        plan.on = true;
        std::fprintf(stderr, "[cores] %zu cores: game on processor %u, VU1 on %u, GS on %u, renderer on %u, the rest on the others\n", cores,
                     chosen[0]->first, chosen[1]->first, chosen[2]->first, chosen[3]->first);
        return plan;
    }
}

void ps2x_cores::claim(Role role) noexcept
{
    try
    {
        static std::mutex s_mutex;
        std::lock_guard<std::mutex> lock(s_mutex);
        static const Plan s_plan = makePlan();
        const size_t n = static_cast<size_t>(role);
        if (!s_plan.on || n >= kRoles)
            return;
        s_plan.setThread(GetCurrentThread(), s_plan.sets[n].data(), static_cast<ULONG>(s_plan.sets[n].size()));
        if (role == Role::Game) // the one that is full first
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    }
    catch (...)
    {
        // only speed
    }
}
#else
void ps2x_cores::claim(Role) noexcept {}
#endif
