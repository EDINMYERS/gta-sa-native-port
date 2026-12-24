#ifndef PS2RECOMP_REGISTER_CACHE_H
#define PS2RECOMP_REGISTER_CACHE_H

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

namespace ps2recomp
{
    // [general].register_cache: inside a stretch of code without a label or a call, guest registers live in C++ locals.
    // The first use loads one, a write marks it, and flush() stores the marked ones back. ctx is therefore complete at every
    // point where anything else can look at it: calls, checkpoints, returns, labels and every instruction this class does
    // not know. Slow memory accesses are no such point: the runtime reads no cached register there, only the pc, which
    // they get as an argument (a tag: the address, plus 1 in a branch delay slot).
    class RegisterCache
    {
    public:
        // Rewrites the C++ of one instruction, as the translators write it, to work on the locals; `out` gets the loads and
        // declarations it needs, then the code. False: it touches something unknown, and neither `out` nor the state changed.
        // conditionalWrite: a register write in it may not happen (movz, a trapping add), so the old value must be there.
        bool rewrite(const std::string &code, uint32_t pcTag, bool conditionalWrite, std::string_view indent, std::string &out);

        // The same for an expression that only reads registers: `out` gets the loads, the result is the new expression.
        std::string expression(const std::string &code, std::string_view indent, std::string &out);

        // Stores every changed register; the locals stay usable.
        std::string flush(std::string_view indent);

        // Nothing is known any more (ctx was changed by somebody else); the declared locals can be used again.
        void forget();

        // A new C++ scope: also nothing declared.
        void reset() { *this = RegisterCache{}; }

    private:
        struct Local
        {
            bool declared = false;
            bool valid = false; // holds the value of now
            bool dirty = false; // holds a value that ctx does not have
        };
        struct Uses;

        std::string scan(const std::string &code, size_t begin, size_t end, uint32_t pcTag, Uses &uses) const;
        void load(const Uses &uses, bool conditionalWrite, std::string_view indent, std::string &out);
        void commit(const Uses &uses);
        void needLow(uint32_t reg, std::string_view indent, std::string &out);
        void needWide(uint32_t reg, std::string_view indent, std::string &out);

        // m_low holds bits 0-63, m_wide all 128. Both valid: equal. m_wide dirty but not valid: only its upper half counts.
        std::array<Local, 32> m_low{};
        std::array<Local, 32> m_wide{};
        std::array<Local, 32> m_fpr{};
        std::array<Local, 32> m_vf{};
        Local m_facc{};
        Local m_vacc{};
        Local m_condition{}; // the compare bit of fcr31
    };
}

#endif // PS2RECOMP_REGISTER_CACHE_H
