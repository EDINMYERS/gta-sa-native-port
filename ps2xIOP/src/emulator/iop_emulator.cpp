#include "iop_emulator.h"
#include "imports/iop_cdvd.h"
#include "imports/iop_dmacman.h"
#include "core/iop_cpu.h"
#include "imports/iop_heaplib.h"
#include "imports/iop_imports.h"
#include "imports/iop_intrman.h"
#include "imports/iop_ioman.h"
#include "core/iop_kernel.h"
#include "imports/iop_loadcore.h"
#include "core/iop_memory.h"
#include "services/iop_module_loader.h"
#include "services/iop_rpc.h"
#include "imports/iop_stdio.h"
#include "imports/iop_sysclib.h"
#include "imports/iop_sysmem.h"
#include "imports/iop_timrman.h"
#include "imports/iop_vblank.h"
#include "iop_emulator_const.h"
#include "ps2x/iop/counted_log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <cctype>
#include <map>
#include <optional>
#include <span>
#include <sstream>
#include <utility>

namespace ps2x::iop::detail
{
    namespace
    {
        constexpr uint32_t kRamSize = IopMemory::RamSize;
        constexpr uint32_t kKernelHeapBase = IopMemory::HeapBase;
        constexpr uint32_t kKernelHeapLimit = IopMemory::HeapLimit;
        constexpr uint32_t kCallStackBase = kKernelHeapLimit;
        constexpr uint32_t kCallStackLimit = 0x001FFF00u;
        constexpr uint32_t kCallStackSize = 0x2000u;
        constexpr uint32_t kCallStackCapacity = (kCallStackLimit - kCallStackBase) / kCallStackSize;
        constexpr uint64_t kCdvdCompletionCycles = 128u;
        constexpr uint64_t kSifDmaCompletionCycles = 128u;
        // IOP time run ahead of the EE (synchronous waits, RPC priority waits, slice overshoot) is paid
        // back by later EE time, but never more than this much: one long boot wait must not freeze the
        // IOP for seconds afterwards. Override with PS2X_IOP_DEBT_CAP_MS.
        constexpr uint64_t kDefaultIopDebtCapMs = 250u;

        bool envFlag(const char *name)
        {
            const char *value = std::getenv(name);
            return value && *value && std::strcmp(value, "0") != 0;
        }

        uint64_t iopDebtCapCycles()
        {
            uint64_t ms = kDefaultIopDebtCapMs;
            if (const char *value = std::getenv("PS2X_IOP_DEBT_CAP_MS"); value && *value)
            {
                char *end = nullptr;
                const unsigned long long parsed = std::strtoull(value, &end, 10);
                if (end != value)
                    ms = std::min<unsigned long long>(parsed, 3'600'000ull);
            }
            return ms * kIopClockHz / 1000u;
        }

        uint32_t physicalAddress(uint32_t address)
        {
            return IopMemory::physicalAddress(address);
        }

        int32_t sign16(uint32_t value)
        {
            return static_cast<int16_t>(value & 0xFFFFu);
        }

        bool iequals(std::string_view lhs, std::string_view rhs)
        {
            if (lhs.size() != rhs.size())
                return false;
            for (size_t i = 0; i < lhs.size(); ++i)
            {
                if (std::tolower(static_cast<unsigned char>(lhs[i])) !=
                    std::tolower(static_cast<unsigned char>(rhs[i])))
                    return false;
            }
            return true;
        }

    }

    class IopEmulator::Impl final : public IopGuestExecutor
    {
    public:
        using CpuState = IopCpuState;

        struct Module
        {
            int id = 0;
            std::string path;
            std::string name;
            uint32_t base = 0;
            uint32_t size = 0;
            uint32_t entry = 0;
            uint32_t gp = 0;
            bool resident = false;
            bool reserved = false;
        };

        struct GuestCallback
        {
            uint32_t function = 0;
            uint32_t gp = 0;
        };

        struct ScheduledGuestCallback
        {
            uint32_t function = 0u;
            uint32_t gp = 0u;
            uint32_t argument = 0u;
        };

        explicit Impl(IopHost &hostRef)
            : host(hostRef),
              sysmem(host, memory),
              kernel(memory),
              cdvd(host, memory, kernel),
              vblank(kernel),
              rpc(host, memory, kernel),
              sysclib(memory),
              stdio(host, memory),
              heaplib(memory),
              intrman(memory),
              dmacman(memory),
              timrman(),
              ioman(host, memory),
              cpuCore(memory),
              imports(memory),
              loadcore(memory, imports)
        {
            reset();
        }

        void reset()
        {
            memory.reset();
            attachMemoryCard();
            kernel.reset();
            modules.clear();
            imports.reset();
            rpc.reset();
            cdvd.reset();
            intrman.reset();
            timrman.reset();
            ioman.reset();
            pendingDmaInterrupts.clear();
            earliestDmaInterrupt = UINT64_MAX;
            pendingGuestCallbacks.clear();
            nextModuleId = 1;
            totalCycles = 0;
            spu2Cycle = 0;
            spu2Output.clear();
            totalInstructions = 0;
            eeCycleCarry = 0;
            eeIopTarget = 0;
            eeWaitSurplus = 0u;
            eeWaitDepth = 0u;
            eeWaitStart = 0u;
            timing = {};
            activeCpu = nullptr;
            lastError.clear();
            servicingDmaInterrupts = false;
            servicingGuestCallbacks = false;
            callDepth = 0u;
            secrMcCommandHandler = {};
            secrMcDevIdHandler = {};
            checkKelfPathCallback = {};
        }

        uint8_t read8(uint32_t address) const
        {
            return memory.read8(address);
        }

        uint16_t read16(uint32_t address) const
        {
            return memory.read16(address);
        }

        uint32_t read32(uint32_t address) const
        {
            return memory.read32(address);
        }

        void write8(uint32_t address, uint8_t value)
        {
            memory.write8(address, value);
            schedulePendingDma();
        }

        void write16(uint32_t address, uint16_t value)
        {
            memory.write16(address, value);
            schedulePendingDma();
        }

        void write32(uint32_t address, uint32_t value)
        {
            memory.write32(address, value);
            schedulePendingDma();
        }

        void attachMemoryCard()
        {
            // Slot 1 is a raw card image next to the folder the HLE memory card services use.
            const std::string root = host.hostPath(HostPathKind::MemoryCardRoot);
            if (root.empty())
                return;
            (void)memory.attachMemoryCard(0, root + ".ps2");
        }

        void schedulePendingDma()
        {
            if (!memory.hasDmaStart())
                return;
            while (const auto dma = memory.takeDmaStart())
            {
                pendingDmaInterrupts[dma->irq] = totalCycles + dma->delayCycles;
                earliestDmaInterrupt = std::min(earliestDmaInterrupt, totalCycles + dma->delayCycles);
            }
        }

        bool readRam(uint32_t address, void *destination, size_t size) const
        {
            return memory.readRam(address, destination, size);
        }

        bool writeRam(uint32_t address, const void *source, size_t size)
        {
            return memory.writeRam(address, source, size);
        }

        bool zeroRam(uint32_t address, size_t size)
        {
            return memory.zeroRam(address, size);
        }

        bool isHardwareAddress(uint32_t phys) const
        {
            return memory.isHardwareAddress(phys);
        }

        uint32_t allocate(uint32_t size, uint32_t alignment = 16u, std::optional<uint32_t> fixed = std::nullopt)
        {
            return memory.allocate(size, alignment, fixed);
        }

        bool freeAllocation(uint32_t address)
        {
            return memory.freeAllocation(address);
        }

        void log(LogLevel level, std::string_view text)
        {
            host.log(level, text);
        }

        bool interruptPending(const CpuState &cpu) const
        {
            const uint32_t status = cpu.cop0[12];
            if ((status & 1u) == 0u)
                return false;
            if ((status & 0x2u) != 0u)
                return false;
            return memory.interruptControl() != 0u && (memory.interruptStatus() & memory.interruptMask()) != 0u;
        }

        bool checkInterrupt(CpuState &cpu)
        {
            if (!interruptPending(cpu))
                return false;
            cpu.cop0[13] |= 0x400u;
            cpuCore.raiseException(cpu, 0u, cpu.pc, false);
            return true;
        }

        enum class ImportDisposition
        {
            Handled,
            JumpToGuest,
            Missing,
        };

        ImportDisposition dispatchImport(const IopImportCall &call, CpuState &cpu)
        {
            const uint32_t a0 = cpu.gpr[4];
            auto setV0 = [&](uint32_t value)
            {
                cpu.gpr[2] = value;
            };

            if (iequals(call.library, "sysmem") && sysmem.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (iequals(call.library, "cdvdman") && cdvd.dispatchImport(call.ordinal, cpu, totalCycles))
            {
                if (const auto callback = cdvd.takeCompletionCallback())
                {
                    // delayCycles is non-zero only with PS2X_CD_TIMING=1 (seek + transfer time).
                    pendingGuestCallbacks.emplace(
                        totalCycles + std::max(kCdvdCompletionCycles, callback->delayCycles),
                        ScheduledGuestCallback{
                            callback->address,
                            callback->gp,
                            callback->reason,
                        });
                }
                return ImportDisposition::Handled;
            }

            if (iequals(call.library, "loadcore") && loadcore.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            if (!kernel.inThread() && callDepth > 0u)
                waitOutsideThread(call.library, call.ordinal, cpu);

            if (iequals(call.library, "thbase") || iequals(call.library, "threadman"))
            {
                return kernel.dispatchThreadImport(call.ordinal, cpu, totalCycles)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "thsemap"))
            {
                return kernel.dispatchSemaphoreImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "thevent"))
            {
                return kernel.dispatchEventImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "sifcmd"))
            {
                return rpc.dispatchSifCmdImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "intrman") && intrman.dispatchImport(call.ordinal, cpu, *this))
                return ImportDisposition::Handled;
            if (iequals(call.library, "secrman"))
            {
                switch (call.ordinal)
                {
                case 4: // SecrSetMcCommandHandler
                    secrMcCommandHandler = {a0, cpu.gpr[28]};
                    setV0(0);
                    return ImportDisposition::Handled;
                case 5: // SecrSetMcDevIDHandler
                    secrMcDevIdHandler = {a0, cpu.gpr[28]};
                    setV0(0);
                    return ImportDisposition::Handled;
                case 6: // SecrAuthCard(port, slot, cnum)
                    // Without the ROM's MagicGate keys the handshake cannot be replayed; the emulated
                    // card is genuine by construction, so report it authenticated as the BIOS would.
                    setV0(1);
                    return ImportDisposition::Handled;
                case 7: // SecrResetAuthCard
                    setV0(0);
                    return ImportDisposition::Handled;
                default:
                    break;
                }
            }
            if (iequals(call.library, "modload") && call.ordinal == 13u)
            {
                checkKelfPathCallback = {a0, cpu.gpr[28]};
                setV0(0);
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "ioman") && ioman.dispatchImport(call.ordinal, cpu, *this))
                return ImportDisposition::Handled;
            if (iequals(call.library, "sifman") && call.ordinal == 32u)
            {
                // sceSifSetDmaIntr(transfers, count, callback, argument): the copy is sceSifSetDma's,
                // and completion runs the callback as the SIF0 DMA interrupt would.
                const uint32_t callback = cpu.gpr[6];
                const uint32_t argument = cpu.gpr[7];
                (void)rpc.dispatchSifManImport(7u, cpu);
                noteTransferResult(cpu);
                if (cpu.gpr[2] != 0u && callback != 0u)
                {
                    pendingGuestCallbacks.emplace(totalCycles + kSifDmaCompletionCycles,
                                                  ScheduledGuestCallback{callback, cpu.gpr[28], argument});
                }
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "sifman"))
            {
                const bool known = rpc.dispatchSifManImport(call.ordinal, cpu);
                if (call.ordinal == 7u)
                    noteTransferResult(cpu);
                return known ? ImportDisposition::Handled : ImportDisposition::Missing;
            }
            if (iequals(call.library, "vblank") && vblank.dispatchImport(call.ordinal, cpu, totalCycles))
                return ImportDisposition::Handled;
            if (iequals(call.library, "timrman") && timrman.dispatchImport(call.ordinal, cpu, totalCycles))
                return ImportDisposition::Handled;
            if (iequals(call.library, "dmacman") && dmacman.dispatchImport(call.ordinal, cpu))
            {
                // A started channel (SIO2, SPU) queues its completion here, before the caller resumes.
                schedulePendingDma();
                return ImportDisposition::Handled;
            }
            if (iequals(call.library, "stdio") && stdio.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;
            if (iequals(call.library, "sysclib"))
            {
                return sysclib.dispatchImport(call.ordinal, cpu)
                           ? ImportDisposition::Handled
                           : ImportDisposition::Missing;
            }
            if (iequals(call.library, "heaplib") && heaplib.dispatchImport(call.ordinal, cpu))
                return ImportDisposition::Handled;

            const uint32_t target = imports.resolve(call.library, call.ordinal, call.version);
            if (target != 0u)
            {
                cpu.pc = target;
                cpu.branchPending = false;
                return ImportDisposition::JumpToGuest;
            }

            setV0(0);
            return ImportDisposition::Missing;
        }

        // A module asked for a function that neither we nor a loaded module has: it goes on without the work being done.
        void noteMissingImport(const IopImportCall &call, const CpuState &cpu)
        {
            const uint64_t count = ++missingImports[{call.library, call.ordinal}];
            if (!countedLogDue(count))
                return;
            std::ostringstream out;
            out << "[IOP] unhandled import " << call.library << ':' << call.ordinal
                << " version=0x" << std::hex << call.version << " pc=0x" << cpu.pc << " ra=0x" << cpu.gpr[31]
                << std::dec << " (" << count << " so far)";
            log(LogLevel::Warning, out.str());
        }

        // sceSifSetDma answered 0: nothing (or not everything) was copied to the EE.
        void noteTransferResult(const CpuState &cpu)
        {
            if (cpu.gpr[2] != 0u || !countedLogDue(++failedTransfers))
                return;
            std::ostringstream out;
            out << "[IOP] sceSifSetDma failed: list=0x" << std::hex << cpu.gpr[4] << " ra=0x" << cpu.gpr[31]
                << std::dec << " count=" << cpu.gpr[5];
            uint32_t first[3]{};
            if (memory.readRam(cpu.gpr[4], first, sizeof(first)))
                out << std::hex << " first: src=0x" << first[0] << " dest=0x" << first[1] << " size=0x" << first[2] << std::dec;
            out << " (" << failedTransfers << " so far)";
            log(LogLevel::Warning, out.str());
        }

        // A call into the IOP that did not come back: its instructions ran out, or it stopped at a wait nobody can end here.
        void noteCutCall(uint32_t address, uint32_t budget, const CpuState &cpu)
        {
            const uint64_t count = ++cutCalls[address];
            if (!countedLogDue(count))
                return;
            std::ostringstream out;
            out << "[IOP] call to 0x" << std::hex << address << (cpu.yielded ? " stopped at a wait" : " cut off")
                << " at pc=0x" << cpu.pc << " ra=0x" << cpu.gpr[31] << std::dec << ", limit " << budget << " instructions ("
                << count << " so far)";
            log(LogLevel::Warning, out.str());
        }

        bool step(CpuState &cpu)
        {
            if (cpu.stopped)
                return false;
            if (cpu.pc == kThreadReturnSentinel || cpu.pc == kCallReturnSentinel)
            {
                cpu.stopped = true;
                return false;
            }
            if (physicalAddress(cpu.pc) >= kRamSize)
            {
                std::ostringstream out;
                out << "[IOP] execution outside RAM pc=0x" << std::hex << cpu.pc;
                log(LogLevel::Error, out.str());
                cpu.stopped = true;
                return false;
            }
            if (checkInterrupt(cpu))
                return true;

            // Import stubs are 'jr ra' followed by the ordinal; skip the registry for every other instruction.
            constexpr uint32_t kJrRa = 0x03E00008u;
            const uint32_t instruction = memory.read32(cpu.pc);
            if (instruction == kJrRa) [[unlikely]]
            {
                if (const auto import = imports.decode(cpu.pc))
                {
                    const ImportDisposition disposition = dispatchImport(*import, cpu);
                    if (disposition == ImportDisposition::Missing) [[unlikely]]
                        noteMissingImport(*import, cpu);
                    ++totalInstructions;
                    ++totalCycles;
                    if (disposition == ImportDisposition::JumpToGuest)
                        return true;
                    cpu.pc = cpu.gpr[31];
                    cpu.branchPending = false;
                    return !cpu.stopped;
                }
            }

            const bool running = cpuCore.executeInstruction(cpu, instruction);
            if (memory.hasDmaStart()) [[unlikely]]
                schedulePendingDma();
            ++totalInstructions;
            ++totalCycles;
            return running;
        }

        // untilInterruptsOn: also stop as soon as the code has interrupts on again (the end of a CpuSuspendIntr section).
        uint32_t runCpu(CpuState &cpu, uint32_t instructionBudget, bool untilInterruptsOn = false)
        {
            CpuState *previous = activeCpu;
            activeCpu = &cpu;
            const uint64_t start = totalInstructions;
            while (!cpu.stopped && !cpu.yielded && totalInstructions - start < instructionBudget)
            {
                if (plainMode != 0u)
                {
                    // Instructions that only touch registers and RAM run in one go, up to the first moment at which the checks
                    // behind step() would find something due. What runPlain stops at is step()'s.
                    const uint64_t budget = instructionBudget - (totalInstructions - start);
                    const uint64_t room = std::min(budget, cyclesUntilService());
                    if (room != 0u && !memory.hasDmaStart() && !interruptPending(cpu))
                    {
                        const uint32_t ran = runPlain(cpu, static_cast<uint32_t>(room));
                        totalInstructions += ran;
                        totalCycles += ran;
                        if (ran == room)
                        {
                            serviceBetweenInstructions();
                            continue;
                        }
                    }
                }
                if (!step(cpu))
                    break;
                // CpuSuspendIntr holds every interrupt back until CpuResumeIntr. LIBSD relies on it: it changes the SPU2
                // ATTR register with load/change/store there, and its DMA handler clears two bits of the same register.
                serviceBetweenInstructions();
                if (untilInterruptsOn && memory.interruptControl() != 0u)
                    break;
            }
            activeCpu = previous;
            return static_cast<uint32_t>(totalInstructions - start);
        }

        void serviceBetweenInstructions()
        {
            if (memory.interruptControl() == 0u)
                return;
            if (!servicingDmaInterrupts && totalCycles >= earliestDmaInterrupt)
                servicePendingDmaInterrupts();
            if (!servicingGuestCallbacks && !pendingGuestCallbacks.empty())
                servicePendingGuestCallbacks();
        }

        // How many cycles from now serviceBetweenInstructions() first has something to do (0: at once).
        uint64_t cyclesUntilService() const
        {
            uint64_t due = UINT64_MAX;
            if (memory.interruptControl() != 0u)
            {
                if (!servicingDmaInterrupts)
                    due = earliestDmaInterrupt;
                if (!servicingGuestCallbacks && !pendingGuestCallbacks.empty())
                    due = std::min(due, pendingGuestCallbacks.begin()->first);
            }
            return due == UINT64_MAX ? due : due - std::min(due, totalCycles);
        }

        uint32_t runPlain(CpuState &cpu, uint32_t instructions)
        {
            if (plainMode == 1u)
                return cpuCore.runPlain(cpu, instructions);
            uint32_t ran = 0u;
            const uint32_t pc = cpu.pc;
            const bool same = cpuCore.runPlainChecked(cpu, instructions, ran);
            plainChecked += ran;
            if (!same && ++plainDiffers <= 20u)
                std::fprintf(stderr, "[IOP:plain] differs: %u instructions from pc 0x%x\n", ran, pc);
            if (plainChecked >= plainReportAt)
            {
                plainReportAt = plainChecked + 100'000'000u;
                std::fprintf(stderr, "[IOP:plain] %llu instructions checked, %llu runs differ\n",
                             static_cast<unsigned long long>(plainChecked), static_cast<unsigned long long>(plainDiffers));
            }
            return ran;
        }

        uint32_t callFunction(uint32_t address,
                              uint32_t a0,
                              uint32_t a1,
                              uint32_t a2,
                              uint32_t a3,
                              uint32_t gp,
                              uint32_t budget = kMaxCallInstructions)
        {
            struct CallDepthGuard
            {
                uint32_t &depth;
                ~CallDepthGuard() { --depth; }
            };

            const uint32_t depth = callDepth++;
            const CallDepthGuard depthGuard{callDepth};
            CpuState cpu{};
            cpu.pc = address;
            cpu.gpr[4] = a0;
            cpu.gpr[5] = a1;
            cpu.gpr[6] = a2;
            cpu.gpr[7] = a3;
            cpu.gpr[28] = gp;
            if (depth < kCallStackCapacity)
            {
                const uint32_t stackTop = kCallStackLimit - depth * kCallStackSize;
                cpu.gpr[29] = stackTop - 32u;
            }
            else if (activeCpu && activeCpu->gpr[29] > kCallStackBase + kStackGuardBytes)
            {
                // Extremely deep re-entrancy borrows unused space below the
                // suspended caller's live frame. Stack growth remains away
                // from the caller, so its saved registers stay intact.
                cpu.gpr[29] = (activeCpu->gpr[29] - kStackGuardBytes) & ~15u;
            }
            else
            {
                cpu.gpr[29] = kCallStackBase - 32u;
            }
            cpu.gpr[31] = kCallReturnSentinel;
            runCpu(cpu, budget);
            if (!cpu.stopped) [[unlikely]]
                noteCutCall(address, budget, cpu);
            return cpu.gpr[2];
        }

        uint32_t executeGuestFunction(uint32_t address,
                                      uint32_t a0,
                                      uint32_t a1,
                                      uint32_t a2,
                                      uint32_t a3,
                                      uint32_t gp) override
        {
            return callFunction(address, a0, a1, a2, a3, gp);
        }

        uint32_t executeGuestFunctionWithBudget(uint32_t address,
                                                uint32_t a0,
                                                uint32_t a1,
                                                uint32_t a2,
                                                uint32_t a3,
                                                uint32_t gp,
                                                uint32_t instructionBudget) override
        {
            return callFunction(address, a0, a1, a2, a3, gp, instructionBudget);
        }

        // Not that good to use exception handling for control flow but will do for now
        void servicePendingDmaInterrupts()
        {
            if (servicingDmaInterrupts || pendingDmaInterrupts.empty())
                return;

            servicingDmaInterrupts = true;

            std::vector<int> completed;
            earliestDmaInterrupt = UINT64_MAX;
            for (auto it = pendingDmaInterrupts.begin(); it != pendingDmaInterrupts.end();)
            {
                if (it->second > totalCycles)
                {
                    earliestDmaInterrupt = std::min(earliestDmaInterrupt, it->second);
                    ++it;
                    continue;
                }
                completed.push_back(it->first);
                it = pendingDmaInterrupts.erase(it);
            }
            try
            {
                for (const int irq : completed)
                    (void)intrman.dispatchInterrupt(irq, *this);
            }
            catch (...)
            {
                servicingDmaInterrupts = false;
                throw;
            }
            servicingDmaInterrupts = false;
        }

        void servicePendingGuestCallbacks()
        {
            if (servicingGuestCallbacks || pendingGuestCallbacks.empty())
                return;

            std::vector<ScheduledGuestCallback> callbacks;
            for (auto it = pendingGuestCallbacks.begin(); it != pendingGuestCallbacks.end();)
            {
                if (it->first > totalCycles)
                    break;
                callbacks.push_back(it->second);
                it = pendingGuestCallbacks.erase(it);
            }
            if (callbacks.empty())
                return;

            servicingGuestCallbacks = true;
            try
            {
                for (const ScheduledGuestCallback &callback : callbacks)
                {
                    if (callback.function != 0u)
                    {
                        (void)callFunction(callback.function,
                                           callback.argument,
                                           0u,
                                           0u,
                                           0u,
                                           callback.gp,
                                           100000u);
                    }
                }
            }
            catch (...)
            {
                servicingGuestCallbacks = false;
                throw;
            }
            servicingGuestCallbacks = false;
        }

        void runCycles(uint64_t cycles) noexcept
        {
            runCyclesUntil(cycles, []()
                           { return false; });
        }

        // The EE stands still while the IOP runs for one of its waits, and all of that is extra IOP time. So a wait ends at the
        // moment its condition is met (a thread blocked, a section with interrupts off ended), not at the end of a slice.
        template <typename Done>
        void runWaitSlice(uint64_t cycles, const Done &done) noexcept
        {
            if (exactWaits)
                runCyclesUntil(cycles, done, true);
            else
                runCycles(cycles);
        }

        // Up to `cycles`, or until done() is true: asked between threads and, with stopAfterSection, also where a thread that
        // was stopped inside CpuSuspendIntr has interrupts on again.
        template <typename Done>
        void runCyclesUntil(uint64_t cycles, const Done &done, bool stopAfterSection = false) noexcept
        {
            try
            {
                const uint64_t target = totalCycles + cycles;
                while (totalCycles < target && !done())
                {
                    advanceSpu2();
                    if (!kernel.hasCriticalSectionInProgress()) // a slice that ended inside CpuSuspendIntr goes on first
                    {
                        servicePendingDmaInterrupts();
                        servicePendingGuestCallbacks();
                        timrman.serviceDue(totalCycles, *this);
                        if (done())
                            break;
                    }
                    IopThread *next = kernel.beginNextReady(totalCycles);
                    if (!next)
                    {
                        uint64_t nextWake = kernel.nextWakeCycle(target);
                        for (const auto &[irq, completionCycle] : pendingDmaInterrupts)
                            nextWake = std::min(nextWake, completionCycle);
                        if (!pendingGuestCallbacks.empty())
                            nextWake = std::min(nextWake, pendingGuestCallbacks.begin()->first);
                        nextWake = timrman.nextEventCycle(nextWake);
                        // AutoDMA completions fall on SPU2 block boundaries; sleeping past them starves streams.
                        nextWake = std::min(nextWake, spu2Cycle + static_cast<uint64_t>(memory.spu2FramesUntilBlock()) * IopSpu2::kCyclesPerSample);
                        totalCycles = std::max(totalCycles + 1u, std::min(target, nextWake));
                        continue;
                    }
                    const uint64_t before = totalCycles;
                    runCpu(next->cpu, static_cast<uint32_t>(std::min<uint64_t>(kDefaultSlice, target - totalCycles)),
                           stopAfterSection && memory.interruptControl() == 0u);
                    kernel.endTimeslice(*next, kThreadReturnSentinel);
                    if (totalCycles == before)
                        ++totalCycles;
                }
            }
            catch (...)
            {
                // Runtime scheduling must never throw through EeScheduler::accountCycles().
            }
        }

        // RPC handlers run synchronously, outside any IOP thread, so a blocking wait cannot park them. The
        // real server thread would sleep while the rest of the IOP keeps running, so do exactly that here:
        // run other threads, timers and interrupts until the wait can be satisfied.
        void waitOutsideThread(std::string_view library, uint16_t ordinal, const CpuState &cpu)
        {
            constexpr uint64_t kSliceCycles = 2048u;
            // Module start routines also wait here (e.g. GTA SA's IOPAUDIO waits for its Load Manager thread
            // to scan ~60 files on disc, which takes several seconds of IOP time). Giving up after one second
            // made that init fail; allow 30 seconds of IOP time before falling back to not blocking.
            constexpr uint64_t kGiveUpCycles = kIopClockHz * 30u;
            std::function<bool()> ready;
            uint64_t wakeCycle = 0u;
            if (iequals(library, "thevent") && ordinal == 10u) // WaitEventFlag
                ready = [&, id = static_cast<int>(cpu.gpr[4]), bits = cpu.gpr[5], mode = cpu.gpr[6]]()
                { return kernel.eventFlagReady(id, bits, mode); };
            else if (iequals(library, "thsemap") && ordinal == 8u) // WaitSema
                ready = [&, id = static_cast<int>(cpu.gpr[4])]()
                { return kernel.semaphoreReady(id); };
            else if ((iequals(library, "thbase") || iequals(library, "threadman")) && ordinal == 33u) // DelayThread
            {
                wakeCycle = totalCycles + (static_cast<uint64_t>(cpu.gpr[4]) * kIopClockHz + 999'999ull) / 1'000'000ull;
                ready = [&]()
                { return totalCycles >= wakeCycle; };
            }
            else
                return;

            // The waiting handler's instruction budget must not be spent by the code that runs meanwhile, and its own
            // interrupt state must come back: every thread slice ends with interrupts on.
            const uint64_t instructionsBefore = totalInstructions;
            const uint32_t interruptsBefore = memory.interruptControl();
            const uint64_t giveUp = totalCycles + kGiveUpCycles;
            // As in handleRpc, a thread stopped inside CpuSuspendIntr finishes that section first, also when the wait is
            // over (a delay then runs past wakeCycle). The handler has interrupts on: a DMA that completed meanwhile would
            // run its interrupt handler in the middle of the section.
            const auto over = [&]()
            { return ready() && !kernel.hasCriticalSectionInProgress(); };
            const uint64_t cyclesBefore = totalCycles;
            while (!over() && totalCycles < giveUp)
                runWaitSlice(wakeCycle > totalCycles ? std::min(kSliceCycles, wakeCycle - totalCycles) : kSliceCycles, over);
            timing.windowInnerWait += totalCycles - cyclesBefore;
            totalInstructions = instructionsBefore;
            memory.setInterruptControl(interruptsBefore);
        }

        // The handler stands in for the server's own thread, which only gets the CPU once every ready
        // thread that outranks it has blocked. Running it at once lets a stop request tear down objects
        // a more urgent thread is still iterating (CRI's PSM thread then calls through a freed vtable).
        RpcResult handleRpc(const RpcRequest &request)
        {
            const int priority = rpc.serverPriority(request.sid);
            // The request arrives as a SIF interrupt, so a thread stopped inside CpuSuspendIntr also keeps the
            // server out until it re-enables interrupts, whatever its priority.
            const auto outranked = [&]()
            { return priority >= 0 && kernel.hasReadyAtOrAbove(priority); };
            const auto mayRun = [&]()
            { return !kernel.hasCriticalSectionInProgress() && !outranked(); };
            constexpr uint64_t kSliceCycles = 2048u;
            const uint64_t giveUp = totalCycles + kIopClockHz; // a busy-looping thread must not hang the EE
            ++timing.windowRpcs;
            while (!mayRun() && totalCycles < giveUp)
            {
                uint64_t &waited = outranked() ? timing.windowRankWait : timing.windowSectionWait;
                const uint64_t cyclesBefore = totalCycles;
                runWaitSlice(kSliceCycles, mayRun);
                waited += totalCycles - cyclesBefore;
            }
            return rpc.handleRpc(request, *this);
        }

        // EE-synchronous entry points (handleRpc, SIF transfers, module load/stop) run while the EE is
        // blocked on the IOP. Every IOP cycle they advance -- RPC handler code, the handleRpc priority
        // wait, waitOutsideThread, module start -- is time the EE spent waiting for the IOP, so it moves
        // the EE-paid target along with it instead of becoming debt.
        //
        // OI-31: f28e0c9 charged that time as debt. In GTA SA's INIT overlay the EE polls the IOP once
        // per frame and each poll ran ~2M IOP instructions outside the scheduler (the log fits an RPC
        // handler spinning its whole kMaxCallInstructions budget). That pinned the debt at the cap and
        // throttled every free-running slice, so the IOP threads the poll was waiting for never ran
        // (debt_ms=250, iop_vs_ee=4.49, audio_rate=0). Credited, a wait never throttles them.
        struct EeWaitScope
        {
            explicit EeWaitScope(Impl &owner) noexcept
                : impl(owner)
            {
                if (impl.eeWaitDepth++ == 0u)
                    impl.eeWaitStart = impl.totalCycles;
            }
            ~EeWaitScope()
            {
                if (--impl.eeWaitDepth == 0u)
                    impl.creditEeWait();
            }
            EeWaitScope(const EeWaitScope &) = delete;
            EeWaitScope &operator=(const EeWaitScope &) = delete;
            Impl &impl;
        };

        void creditEeWait() noexcept
        {
            const uint64_t waited = totalCycles > eeWaitStart ? totalCycles - eeWaitStart : 0u;
            timing.windowEeWait += waited;
            eeIopTarget += waited;
            if (repayEeWait)
                eeWaitSurplus = std::min(eeWaitSurplus + waited, kEeWaitSurplusCap);
            noteTiming();
        }

        // Free-running IOP advance paid for by EE time. The IOP keeps an absolute target clock: the IOP
        // cycle the EE has paid for so far, plus every cycle the EE spent blocked on the IOP (see
        // EeWaitScope). It runs only while it is behind that target, so IOP time that is not needed by
        // any EE wait (slice overshoot, interrupt handlers or guest callbacks that run past the target)
        // is absorbed by later EE time instead of leaking as extra IOP speed. Timers, vblank waits,
        // CDVD/SIF completions and SPU2 AutoDMA are all clocked from totalCycles, so they pause and
        // resume together with it.
        void advanceFromEe(uint64_t iopCycles) noexcept
        {
            timing.windowGranted += iopCycles;
            // An EE grant inside a wait scope (EE cycles accounted from a callback) pays for what it runs
            // itself, so the scope must not credit those cycles a second time.
            const uint64_t before = totalCycles;
            const auto excludeFromWait = [&]()
            {
                if (eeWaitDepth != 0u)
                    eeWaitStart += totalCycles - before;
            };
            if (legacyTiming)
            {
                eeIopTarget += iopCycles;
                if (iopCycles)
                    runCycles(iopCycles);
                excludeFromWait();
                noteTiming();
                return;
            }

            // Forgive debt beyond the cap before this grant applies, so the grant itself is never lost
            // to forgiveness (a cap of 0 then means "never carry debt between EE slices").
            if (totalCycles > eeIopTarget + debtCapCycles)
            {
                const uint64_t floor = totalCycles - debtCapCycles;
                timing.windowForgiven += floor - eeIopTarget;
                eeIopTarget = floor;
            }
            // On the PS2 both clocks run while the EE waits. Here the EE clock stands still during a wait, so the
            // credited time is IOP time the EE never pays: 3 % in GTA SA (iop_rate_mhz 38.0, sound 49.5 kHz).
            // PS2X_IOP_WAIT_REPAY=1 takes it back out of later grants, 1/16 of each (more when it grows), so the IOP threads
            // a poll waits for always keep running (OI-31).
            if (eeWaitSurplus != 0u)
            {
                // A surplus above 20 ms can be heard (the sound chip runs ahead of the host), so it goes back faster: GTA SA's
                // movie player polls the IOP 66,000 times a second, 0.18 s of IOP time per second, more on a faster PC. Never
                // more than half: the IOP threads a poll waits for must go on (OI-31).
                const uint64_t share = !exactWaits || eeWaitSurplus <= kIopClockHz / 50u ? 16u : eeWaitSurplus <= kIopClockHz / 25u ? 4u : 2u;
                const uint64_t repay = std::min(eeWaitSurplus, iopCycles / share);
                eeWaitSurplus -= repay;
                iopCycles -= repay;
            }
            eeIopTarget += iopCycles;
            if (eeIopTarget > totalCycles)
            {
                const uint64_t run = eeIopTarget - totalCycles;
                if (run < iopCycles)
                    timing.windowAbsorbed += iopCycles - run;
                runCycles(run);
            }
            else if (iopCycles)
            {
                timing.windowAbsorbed += iopCycles;
                ++timing.windowThrottled;
            }
            excludeFromWait();
            noteTiming();
        }

        uint64_t currentDebt() const noexcept
        {
            return totalCycles > eeIopTarget ? totalCycles - eeIopTarget : 0u;
        }

        // [iop:timing] once per 5 s of host time, with PS2X_PERF_LOG (next to the [perf] line) or
        // PS2X_IOP_TIMING_LOG. iop_vs_ee is free-running IOP cycles (everything except the ee_wait_ms
        // the EE spent blocked on the IOP) per IOP cycle the EE paid for: 1.000 when locked.
        void noteTiming() noexcept
        {
            timing.windowMaxDebt = std::max(timing.windowMaxDebt, currentDebt());
            if (!timingLog)
                return;
            const auto now = std::chrono::steady_clock::now();
            if (!timing.started)
            {
                timing.started = true;
                timing.lastReport = now;
                timing.lastCycles = totalCycles;
                timing.windowGranted = 0u;
                return;
            }
            const double elapsed = std::chrono::duration<double>(now - timing.lastReport).count();
            if (elapsed < 5.0)
                return;
            const auto ms = [](uint64_t cycles)
            { return static_cast<double>(cycles) * 1000.0 / static_cast<double>(kIopClockHz); };
            const uint64_t ran = totalCycles - timing.lastCycles;
            const uint64_t freeRan = ran > timing.windowEeWait ? ran - timing.windowEeWait : 0u;
            char line[520];
            std::snprintf(line, sizeof(line),
                          "[iop:timing] mode=%s debt_ms=%.1f max_debt_ms=%.1f absorbed_ms=+%.1f forgiven_ms=+%.1f "
                          "ee_wait_ms=+%.1f throttled_slices=+%llu iop_vs_ee=%.4f iop_rate_mhz=%.3f cap_ms=%.0f "
                          "rpcs=+%llu wait_section_ms=+%.1f wait_rank_ms=+%.1f wait_inner_ms=+%.1f surplus_ms=%.1f",
                          legacyTiming ? "legacy" : "ee-paced",
                          ms(currentDebt()),
                          ms(timing.windowMaxDebt),
                          ms(timing.windowAbsorbed),
                          ms(timing.windowForgiven),
                          ms(timing.windowEeWait),
                          static_cast<unsigned long long>(timing.windowThrottled),
                          timing.windowGranted ? static_cast<double>(freeRan) / static_cast<double>(timing.windowGranted) : 0.0,
                          static_cast<double>(ran) / elapsed / 1e6,
                          ms(debtCapCycles),
                          static_cast<unsigned long long>(timing.windowRpcs),
                          ms(timing.windowSectionWait),
                          ms(timing.windowRankWait),
                          ms(timing.windowInnerWait),
                          ms(eeWaitSurplus));
            try
            {
                log(LogLevel::Info, line);
            }
            catch (...)
            {
            }
            const bool started = timing.started;
            timing = {};
            timing.started = started;
            timing.lastReport = now;
            timing.lastCycles = totalCycles;
        }

        void advanceSpu2()
        {
            constexpr size_t kFlushFrames = 512u;
            while (totalCycles - spu2Cycle >= IopSpu2::kCyclesPerSample)
            {
                const uint64_t due = (totalCycles - spu2Cycle) / IopSpu2::kCyclesPerSample;
                // Stop at each AutoDMA block so a completion IRQ can restart the stream before the next pull.
                const uint32_t frames = static_cast<uint32_t>(std::min<uint64_t>(due, memory.spu2FramesUntilBlock()));
                memory.advanceSpu2(frames, spu2Output);
                spu2Cycle += static_cast<uint64_t>(frames) * IopSpu2::kCyclesPerSample;
                schedulePendingDma();
                if (!kernel.hasCriticalSectionInProgress())
                    servicePendingDmaInterrupts();
                if (spu2Output.size() >= kFlushFrames * 2u)
                {
                    host.audioOutput(spu2Output.data(), spu2Output.size() / 2u);
                    spu2Output.clear();
                }
            }
        }

        // Disc modules are loaded from anonymous buffers; their export table names what they are.
        std::string exportedLibraryName(const Module &module) const
        {
            constexpr uint32_t kExportMagic = 0x41C00000u;
            for (uint32_t address = module.base; address + 20u <= module.base + module.size; address += 4u)
            {
                if (memory.read32(address) != kExportMagic)
                    continue;
                std::string name;
                for (uint32_t i = 0; i < 8u; ++i)
                {
                    const char c = static_cast<char>(memory.read8(address + 12u + i));
                    if (c == '\0')
                        break;
                    name.push_back(c);
                }
                return name;
            }
            return {};
        }

        ModuleLoadResult loadImage(std::string path, std::span<const uint8_t> image, const void *arguments, uint32_t argumentSize)
        {
            ModuleLoadResult result{true, -1, -1};
            const IopImageLoadResult loaded = IopModuleLoader::load(image, memory);
            if (!loaded)
            {
                if (loaded.error == IopImageLoadError::InvalidElf)
                    log(LogLevel::Error, "[IOP] rejected invalid/non-MIPS IRX ELF");
                else if (loaded.error == IopImageLoadError::ArenaExhausted)
                    log(LogLevel::Error, "[IOP] module arena exhausted");
                return result;
            }
            if (!loaded.relocationsComplete)
                log(LogLevel::Warning, "[IOP] one or more IRX relocations were unsupported");
            imports.forgetDecodedStubs();
            const char *lockFix = std::getenv("PS2X_IOP_STREAM_LOCK_FIX"); // 0 = off
            if (!(lockFix && lockFix[0] == '0') && IopModuleLoader::fixStreamLockDeadlock(memory, loaded.base, loaded.size))
                log(LogLevel::Info, "[IOP] cdstream: the sound loader takes the drive lock over (deadlock fix)");

            Module module;
            module.id = nextModuleId++;
            module.path = std::move(path);
            const size_t slash = module.path.find_last_of("/\\:");
            module.name = slash == std::string::npos ? module.path : module.path.substr(slash + 1u);
            module.base = loaded.base;
            module.size = loaded.size;
            module.entry = loaded.entry;
            module.gp = loaded.gp;
            module.reserved = loaded.reserved;

            // Module entries take (argc, argv); drivers such as CRI ADX read their configuration
            // ("spucore=1", thread priorities) from argv and silently fall back to defaults otherwise.
            const std::span<const uint8_t> rawArguments(static_cast<const uint8_t *>(arguments),
                                                        arguments ? argumentSize : 0u);
            uint32_t argc = 0u;
            const size_t argvBytes = IopModuleLoader::buildStartArguments(module.name, rawArguments, 0u, argc).size();
            uint32_t args = allocate(static_cast<uint32_t>(argvBytes), 16u);
            if (args)
            {
                const std::vector<uint8_t> argv = IopModuleLoader::buildStartArguments(module.name, rawArguments, args, argc);
                writeRam(args, argv.data(), argv.size());
            }
            else
            {
                argc = 0u;
            }
            // The start function runs outside any thread, like an RPC handler, so the same rule holds: not while a thread is
            // stopped inside CpuSuspendIntr (see handleRpc, also for the limit).
            const uint64_t giveUp = totalCycles + kIopClockHz;
            const auto noSection = [&]()
            { return !kernel.hasCriticalSectionInProgress(); };
            while (!noSection() && totalCycles < giveUp)
                runWaitSlice(2048u, noSection);
            const uint32_t startResult = callFunction(module.entry, argc, args, 0u, 0u, module.gp);
            if (args)
                freeAllocation(args);
            module.resident = startResult == 0u || startResult == 2u;
            result.moduleId = module.id;
            result.startResult = static_cast<int32_t>(startResult);
            modules[module.id] = std::move(module);

            std::ostringstream out;
            out << "[IOP] loaded IRX id=" << result.moduleId
                << " entry=0x" << std::hex << modules[result.moduleId].entry
                << " base=0x" << modules[result.moduleId].base
                << " start=" << std::dec << result.startResult;
            if (const std::string library = exportedLibraryName(modules[result.moduleId]); !library.empty())
                out << " exports=" << library;
            if (argc > 1u)
            {
                out << " args=\"";
                for (const uint8_t c : rawArguments)
                    out << (c == 0u ? ' ' : static_cast<char>(c));
                out << '"';
            }
            log(LogLevel::Info, out.str());
            return result;
        }

        ModuleLoadResult loadModule(std::string_view path, const void *arguments, uint32_t argumentSize)
        {
            std::vector<uint8_t> image;
            if (!IopModuleLoader::readWholeHostFile(host, path, image))
            {
                log(LogLevel::Warning, std::string("[IOP] failed to open IRX '") + std::string(path) + "'");
                return {true, -1, -1};
            }
            return loadImage(std::string(path), image, arguments, argumentSize);
        }

        ModuleLoadResult loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
        {
            std::vector<uint8_t> image;
            // sceSifLoadModuleBuffer takes an IOP address the EE filled with sceSifSetDma;
            // EE memory remains a fallback for hosts that stage the image there.
            if (!IopModuleLoader::readElfFromIopRam(memory, guestAddress, image) &&
                !IopModuleLoader::readElfFromGuest(host, guestAddress, image))
            {
                std::ostringstream out;
                out << "[IOP] no ELF image at buffer 0x" << std::hex << guestAddress << " in IOP or EE memory";
                log(LogLevel::Warning, out.str());
                return {true, -1, -1};
            }
            std::ostringstream tag;
            tag << "buffer@0x" << std::hex << guestAddress;
            return loadImage(tag.str(), image, arguments, argumentSize);
        }

        bool stopModule(int32_t moduleId, int32_t *result)
        {
            auto it = modules.find(moduleId);
            if (it == modules.end())
                return false;
            // A removable IRX normally exposes a stop entry through module metadata. We do not guess it; terminate owned execution and release the image cleanly.
            kernel.terminateThreadsInRange(it->second.base, it->second.size);
            rpc.removeServersInRange(it->second.base, it->second.size);
            imports.eraseRange(it->second.base, it->second.size);
            if (it->second.reserved)
                (void)memory.freeAllocation(it->second.base);
            modules.erase(it);
            kernel.cleanupDeadThreads();
            if (result)
                *result = 0;
            return true;
        }

        IopHost &host;
        IopMemory memory;
        IopSysmem sysmem;
        IopKernel kernel;
        IopCdvd cdvd;
        IopVblank vblank;
        IopRpcBridge rpc;
        IopSysclib sysclib;
        IopStdio stdio;
        IopHeaplib heaplib;
        IopIntrman intrman;
        IopDmacman dmacman;
        IopTimrman timrman;
        IopIoman ioman;
        IopCpuCore cpuCore;
        IopImportRegistry imports;
        IopLoadcore loadcore;
        std::map<int, Module> modules;
        std::map<int, uint64_t> pendingDmaInterrupts;
        // Never later than the earliest entry above, so the per-instruction check can skip the map walk.
        uint64_t earliestDmaInterrupt = UINT64_MAX;
        std::multimap<uint64_t, ScheduledGuestCallback> pendingGuestCallbacks;
        uint32_t nextModuleId = 1;
        uint64_t totalCycles = 0;
        uint64_t spu2Cycle = 0;
        std::vector<int16_t> spu2Output;
        uint64_t totalInstructions = 0;
        uint64_t eeCycleCarry = 0;
        // EE-paced IOP clock, see advanceFromEe. PS2X_IOP_TIMING_LEGACY=1 restores the relative
        // "run n cycles from wherever the IOP is" stepping.
        const bool legacyTiming = envFlag("PS2X_IOP_TIMING_LEGACY");
        const uint64_t debtCapCycles = iopDebtCapCycles();
        const bool timingLog = std::getenv("PS2X_PERF_LOG") != nullptr || envFlag("PS2X_IOP_TIMING_LOG");
        uint64_t eeIopTarget = 0;
        // EE wait time still to be taken back from the grants, see advanceFromEe. The cap keeps a long module load
        // or boot poll from slowing the IOP for seconds afterwards.
        const bool repayEeWait = envFlag("PS2X_IOP_WAIT_REPAY");
        static constexpr uint64_t kEeWaitSurplusCap = kIopClockHz / 4u;
        uint64_t eeWaitSurplus = 0u;
        // Nesting depth of EeWaitScope and the cycle its outermost scope started at.
        uint32_t eeWaitDepth = 0u;
        uint64_t eeWaitStart = 0u;
        struct TimingWindow
        {
            bool started = false;
            std::chrono::steady_clock::time_point lastReport{};
            uint64_t lastCycles = 0u;
            uint64_t windowGranted = 0u;
            uint64_t windowAbsorbed = 0u;
            uint64_t windowForgiven = 0u;
            uint64_t windowEeWait = 0u;
            uint64_t windowThrottled = 0u;
            uint64_t windowMaxDebt = 0u;
            // Why the IOP ran while the EE waited: a thread inside CpuSuspendIntr, threads that outrank an RPC server, and
            // blocking calls of the handler itself. The rest of windowEeWait is handler code.
            uint64_t windowRpcs = 0u, windowSectionWait = 0u, windowRankWait = 0u, windowInnerWait = 0u;
        } timing;
        // PS2X_IOP_WAIT_SLICES=1: waits of the EE end at the end of a 2048-cycle slice, as before 12-24.
        const bool exactWaits = !envFlag("PS2X_IOP_WAIT_SLICES");
        CpuState *activeCpu = nullptr;
        std::string lastError;
        bool servicingDmaInterrupts = false;
        bool servicingGuestCallbacks = false;
        // PS2X_IOP_PLAIN: 1 (default) runs plain instructions in one go (IopCpuCore::runPlain), 0 one by one, 2 both and compares.
        const uint32_t plainMode = []() -> uint32_t
        {
            const char *mode = std::getenv("PS2X_IOP_PLAIN");
            return mode && mode[0] >= '0' && mode[0] <= '2' ? static_cast<uint32_t>(mode[0] - '0') : 1u;
        }();
        uint64_t plainChecked = 0u, plainDiffers = 0u, plainReportAt = 1'000'000u;
        uint32_t callDepth = 0u;
        // How often each of these happened, for the log (see countedLogDue).
        std::map<std::pair<std::string, uint16_t>, uint64_t> missingImports;
        std::map<uint32_t, uint64_t> cutCalls;
        uint64_t failedTransfers = 0u;
        GuestCallback secrMcCommandHandler;
        GuestCallback secrMcDevIdHandler;
        GuestCallback checkKelfPathCallback;
    };

    IopEmulator::IopEmulator(IopHost &host)
        : m_impl(std::make_unique<Impl>(host))
    {
    }

    IopEmulator::~IopEmulator() = default;

    void IopEmulator::reset()
    {
        m_impl->reset();
    }

    ModuleLoadResult IopEmulator::loadModule(std::string_view path, const void *arguments, uint32_t argumentSize)
    {
        const Impl::EeWaitScope wait(*m_impl);
        return m_impl->loadModule(path, arguments, argumentSize);
    }

    ModuleLoadResult IopEmulator::loadModuleBuffer(uint32_t guestAddress, const void *arguments, uint32_t argumentSize)
    {
        const Impl::EeWaitScope wait(*m_impl);
        return m_impl->loadModuleBuffer(guestAddress, arguments, argumentSize);
    }

    bool IopEmulator::stopModule(int32_t moduleId, int32_t *result)
    {
        const Impl::EeWaitScope wait(*m_impl);
        return m_impl->stopModule(moduleId, result);
    }

    int32_t IopEmulator::findModuleByAddress(uint32_t address) const noexcept
    {
        const uint32_t phys = address & 0x1FFFFFFFu;
        for (const auto &[id, module] : m_impl->modules)
        {
            if (phys >= module.base && phys - module.base < module.size)
                return id;
        }
        return -1;
    }

    void IopEmulator::runEeCycles(uint64_t eeCycles) noexcept
    {
        const uint64_t total = m_impl->eeCycleCarry + eeCycles;
        const uint64_t iopCycles = total / 8u;
        m_impl->eeCycleCarry = total % 8u;
        m_impl->advanceFromEe(iopCycles);
    }

    RpcResult IopEmulator::handleRpc(const RpcRequest &request)
    {
        const Impl::EeWaitScope wait(*m_impl);
        return m_impl->handleRpc(request);
    }

    bool IopEmulator::hasRpcServer(uint32_t sid) const noexcept
    {
        return m_impl->rpc.hasServer(sid);
    }

    void IopEmulator::onSifTransfer(const SifTransfer &transfer)
    {
        const Impl::EeWaitScope wait(*m_impl);
        m_impl->rpc.onSifTransfer(transfer);
    }

    uint32_t IopEmulator::allocateMemory(uint32_t size, uint32_t alignment)
    {
        return m_impl->memory.allocate(size, alignment);
    }

    bool IopEmulator::freeMemory(uint32_t address)
    {
        return m_impl->memory.freeAllocation(address);
    }

    bool IopEmulator::readMemory(uint32_t address, void *destination, size_t size) const
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.readRam(address, destination, size);
    }

    bool IopEmulator::writeMemory(uint32_t address, const void *source, size_t size)
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.writeRam(address, source, size);
    }

    bool IopEmulator::zeroMemory(uint32_t address, size_t size)
    {
        return isMemoryRange(address, size) &&
               m_impl->memory.zeroRam(address, size);
    }

    bool IopEmulator::isMemoryRange(uint32_t address, size_t size) const
    {
        const bool physicalSegment = address < IopMemory::RamSize;
        const bool cachedSegment = address >= 0x80000000u && address < 0x80200000u;
        const bool uncachedSegment = address >= 0xA0000000u && address < 0xA0200000u;
        if (!physicalSegment && !cachedSegment && !uncachedSegment)
            return false;
        const uint32_t physical = IopMemory::physicalAddress(address);
        return physical <= IopMemory::RamSize && size <= IopMemory::RamSize - physical;
    }

    uint64_t IopEmulator::cycles() const noexcept
    {
        return m_impl->totalCycles;
    }

    uint64_t IopEmulator::instructions() const noexcept
    {
        return m_impl->totalInstructions;
    }

    uint32_t IopEmulator::loadedModuleCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->modules.size());
    }

    uint32_t IopEmulator::threadCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->kernel.threadCount());
    }

    uint32_t IopEmulator::rpcServerCount() const noexcept
    {
        return static_cast<uint32_t>(m_impl->rpc.serverCount());
    }

}
