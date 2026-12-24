#include "ps2recomp/Emitters/register_cache.h"

#include <cctype>
#include <fmt/format.h>

namespace ps2recomp
{
    // What one piece of code does with the registers.
    struct RegisterCache::Uses
    {
        struct Use
        {
            bool read = false;
            bool write = false;
        };
        struct Gpr
        {
            Use low, wide;
            size_t writeEnd = 0; // position after the write
            bool writes = false;
        };
        std::array<Gpr, 32> gpr{};
        std::array<Use, 32> fpr{};
        std::array<Use, 32> vf{};
        Use facc, vacc, condition;
        bool fcr31 = false; // reads or writes the control register itself
        bool unknown = false;
    };

    namespace
    {
        bool isWordChar(char c)
        {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
        }

        bool startsAt(const std::string &text, size_t pos, std::string_view what)
        {
            return text.compare(pos, what.size(), what) == 0;
        }

        // The position after the parenthesis that closes the one at `open`.
        size_t closing(const std::string &text, size_t open, size_t end)
        {
            int depth = 0;
            for (size_t i = open; i < end; ++i)
            {
                if (text[i] == '(')
                    ++depth;
                else if (text[i] == ')' && --depth == 0)
                    return i + 1;
            }
            return std::string::npos;
        }

        // Reads a decimal number at pos and moves pos behind it; 32 or more: no register.
        uint32_t number(const std::string &text, size_t &pos)
        {
            uint32_t value = 0;
            const size_t start = pos;
            while (pos < text.size() && std::isdigit(static_cast<unsigned char>(text[pos])) && value < 1000u)
                value = value * 10u + static_cast<uint32_t>(text[pos++] - '0');
            return pos == start ? 1000u : value;
        }

        bool isAssignment(const std::string &text, size_t pos)
        {
            while (pos < text.size() && text[pos] == ' ')
                ++pos;
            return pos + 1 < text.size() && text[pos] == '=' && text[pos + 1] != '=';
        }

        // Fields of the context that are never cached and that no slow path looks at.
        constexpr std::string_view kPlainFields[] = {
            "hi1", "lo1", "hi", "lo", "sa", "vi", "vu0_q", "vu0_p", "vu0_i", "vu0_r", "vu0_status", "vu0_mac_flags", "vu0_clip_flags",
            "vu0_cmsar0", "vu0_cmsar1", "vu0_fbrst", "vu0_vpu_stat", "vu0_tpc", "llbit", "lladdr"};

        constexpr std::string_view kCompareTail = ") ? (ctx->fcr31 | 0x800000) : (ctx->fcr31 & ~0x800000);";
    }

    std::string RegisterCache::scan(const std::string &code, size_t begin, size_t end, uint32_t pcTag, Uses &uses) const
    {
        std::string out;
        out.reserve((end - begin) + 32);
        size_t i = begin;
        while (i < end && !uses.unknown)
        {
            const char c = code[i];
            if (startsAt(code, i, "//"))
            {
                const size_t line = code.find('\n', i);
                const size_t stop = line == std::string::npos || line > end ? end : line;
                out.append(code, i, stop - i);
                i = stop;
                continue;
            }
            if (c == '"')
            {
                uses.unknown = true;
                break;
            }
            if (!isWordChar(c))
            {
                out.push_back(c);
                ++i;
                continue;
            }

            size_t wordEnd = i;
            while (wordEnd < end && isWordChar(code[wordEnd]))
                ++wordEnd;
            const std::string_view word(code.data() + i, wordEnd - i);

            const bool isSet = word.starts_with("SET_GPR_");
            if (isSet || word == "GPR_U32" || word == "GPR_S32" || word == "GPR_U64" || word == "GPR_S64" || word == "GPR_VEC")
            {
                const size_t close = closing(code, wordEnd, end);
                size_t pos = wordEnd;
                if (close == std::string::npos || !startsAt(code, pos, "(ctx,"))
                {
                    uses.unknown = true;
                    break;
                }
                pos += 5;
                while (code[pos] == ' ')
                    ++pos;
                const uint32_t reg = number(code, pos);
                if (reg >= 32u)
                {
                    uses.unknown = true;
                    break;
                }
                const std::string_view kind = word.substr(isSet ? 8 : 4);
                if (isSet)
                {
                    if (reg == 0u) // the macro does not even evaluate the value
                    {
                        out += "(void)0";
                        i = close;
                        continue;
                    }
                    const std::string value = scan(code, code.find(',', pos) + 1, close - 1, pcTag, uses);
                    Uses::Gpr &use = uses.gpr[reg];
                    if (use.writes) // written twice: nobody does it, and the bookkeeping below allows one
                    {
                        uses.unknown = true;
                        break;
                    }
                    use.writes = true;
                    use.writeEnd = close;
                    if (kind == "VEC")
                    {
                        use.wide.write = true;
                        out += fmt::format("q{}_ = ({})", reg, value);
                    }
                    else
                    {
                        use.low.write = true;
                        const char *const cast = (kind == "U32" || kind == "S32") ? "(uint64_t)(int64_t)(int32_t)"
                                                 : kind == "ZE32"                  ? "(uint64_t)(uint32_t)"
                                                                                   : "(uint64_t)(int64_t)";
                        out += fmt::format("g{}_ = {}({})", reg, cast, value);
                    }
                }
                else if (reg == 0u)
                {
                    out += kind == "VEC" ? "_mm_setzero_si128()" : kind == "U32" ? "0U"
                                                                 : kind == "S32"   ? "0"
                                                                 : kind == "U64"   ? "0ULL"
                                                                                   : "0LL";
                }
                else
                {
                    Uses::Gpr &use = uses.gpr[reg];
                    if (kind == "VEC")
                    {
                        use.wide.read = true;
                        out += fmt::format("q{}_", reg);
                    }
                    else
                    {
                        use.low.read = true;
                        out += kind == "U32"   ? fmt::format("((uint32_t)g{}_)", reg)
                               : kind == "S32" ? fmt::format("((int32_t)g{}_)", reg)
                               : kind == "S64" ? fmt::format("((int64_t)g{}_)", reg)
                                               : fmt::format("g{}_", reg);
                    }
                    if (use.writes && (use.low.write != use.low.read || use.wide.write != use.wide.read))
                    {
                        uses.unknown = true; // the other half of the pair is read after the write
                        break;
                    }
                }
                i = close;
                continue;
            }

            if (word == "ctx")
            {
                if (!startsAt(code, wordEnd, "->"))
                {
                    uses.unknown = true;
                    break;
                }
                const bool address = !out.empty() && out.back() == '&' && (out.size() < 2 || out[out.size() - 2] != '&') &&
                                     (out.size() < 2 || out[out.size() - 2] == '(' || out[out.size() - 2] == ' ') &&
                                     (out.size() < 3 || out[out.size() - 3] == ',' || out[out.size() - 2] == '(');
                size_t pos = wordEnd + 2;
                size_t fieldEnd = pos;
                while (fieldEnd < end && isWordChar(code[fieldEnd]))
                    ++fieldEnd;
                const std::string_view field(code.data() + pos, fieldEnd - pos);
                if ((field == "f" || field == "vu0_vf") && fieldEnd < end && code[fieldEnd] == '[')
                {
                    size_t index = fieldEnd + 1;
                    const uint32_t reg = number(code, index);
                    if (reg >= 32u || index >= end || code[index] != ']' || address)
                    {
                        uses.unknown = true;
                        break;
                    }
                    ++index;
                    Uses::Use &use = field == "f" ? uses.fpr[reg] : uses.vf[reg];
                    (isAssignment(code, index) ? use.write : use.read) = true;
                    out += fmt::format("{}{}_", field == "f" ? 'f' : 'v', reg);
                    i = index;
                    continue;
                }
                if (field == "f_acc" || field == "vu0_acc")
                {
                    Uses::Use &use = field == "f_acc" ? uses.facc : uses.vacc;
                    (isAssignment(code, fieldEnd) ? use.write : use.read) = true;
                    out += field == "f_acc" ? "facc_" : "vacc_";
                    i = fieldEnd;
                    continue;
                }
                bool plain = field.starts_with("cop0_");
                for (const std::string_view name : kPlainFields)
                    plain = plain || field == name;
                if (field == "fcr31")
                {
                    uses.fcr31 = true;
                    plain = true;
                }
                if (!plain)
                {
                    uses.unknown = true;
                    break;
                }
                out.append(code, i, fieldEnd - i);
                i = fieldEnd;
                continue;
            }

            if (word == "FPU_SET_ACC" && startsAt(code, wordEnd, "(ctx, "))
            {
                const size_t close = closing(code, wordEnd, end);
                if (close == std::string::npos)
                {
                    uses.unknown = true;
                    break;
                }
                out += "facc_ = (" + scan(code, wordEnd + 6, close - 1, pcTag, uses) + ")";
                uses.facc.write = true;
                i = close;
                continue;
            }

            if ((word.starts_with("PS2_PMFHL_") || word == "PS2_PMTHL_LW") && startsAt(code, wordEnd, "(ctx")) // HI and LO only
            {
                out.append(word);
                out += "(ctx";
                i = wordEnd + 4;
                continue;
            }

            if (word.starts_with("READ") || word.starts_with("WRITE")) // READ32(address) and WRITE32(address, value)
            {
                out.append(word);
                out += fmt::format("_AT(0x{:x}u, ", pcTag);
                i = wordEnd + 1;
                continue;
            }

            if (word == "runtime")
            {
                constexpr std::string_view kSignal = "->SignalException(ctx, ";
                if (!startsAt(code, wordEnd, kSignal))
                {
                    uses.unknown = true;
                    break;
                }
                out += fmt::format("Ps2SignalExceptionAt(runtime, ctx, 0x{:x}u, ", pcTag);
                i = wordEnd + kSignal.size();
                continue;
            }

            if (word == "throw" || word == "return" || word == "goto" || word == "extern" || word == "rdram")
            {
                uses.unknown = true;
                break;
            }

            out.append(word);
            i = wordEnd;
        }
        return out;
    }

    void RegisterCache::needLow(uint32_t reg, std::string_view indent, std::string &out)
    {
        Local &low = m_low[reg];
        if (low.valid)
            return;
        out += fmt::format("{}{}g{}_ = {};\n", indent, low.declared ? "" : "uint64_t ", reg,
                           m_wide[reg].valid ? fmt::format("(uint64_t)_mm_cvtsi128_si64(q{}_)", reg) : fmt::format("PS2X_GPR64(ctx, {})", reg));
        low.declared = low.valid = true;
        low.dirty = false; // if ctx does not have it, m_wide is the one that says so
    }

    void RegisterCache::needWide(uint32_t reg, std::string_view indent, std::string &out)
    {
        Local &low = m_low[reg];
        Local &wide = m_wide[reg];
        if (wide.valid)
            return;
        const std::string from = wide.dirty ? fmt::format("q{}_", reg) : fmt::format("ctx->r[{}]", reg);
        const bool insert = low.valid && (low.dirty || wide.dirty); // the low half of ctx (or of the local) is old
        out += fmt::format("{}{}q{}_ = {};\n", indent, wide.declared ? "" : "__m128i ", reg,
                           insert ? fmt::format("_mm_insert_epi64({}, (long long)g{}_, 0)", from, reg) : from);
        wide.declared = wide.valid = true;
    }

    void RegisterCache::load(const Uses &uses, bool conditionalWrite, std::string_view indent, std::string &out)
    {
        for (uint32_t reg = 1; reg < 32u; ++reg)
        {
            const Uses::Gpr &use = uses.gpr[reg];
            if (use.low.read || (conditionalWrite && use.low.write))
                needLow(reg, indent, out);
            if (use.wide.read || (conditionalWrite && use.wide.write))
                needWide(reg, indent, out);
            if (use.low.write && !m_low[reg].declared)
            {
                out += fmt::format("{}uint64_t g{}_;\n", indent, reg);
                m_low[reg].declared = true;
            }
            if (use.wide.write && !m_wide[reg].declared)
            {
                out += fmt::format("{}__m128i q{}_;\n", indent, reg);
                m_wide[reg].declared = true;
            }
        }
        const auto simple = [&](Local &local, const Uses::Use &use, std::string_view type, const std::string &name, const std::string &value)
        {
            if (!use.read && !use.write)
                return;
            if (!local.valid && (use.read || conditionalWrite))
            {
                out += fmt::format("{}{}{} = {};\n", indent, local.declared ? "" : type, name, value);
                local.declared = local.valid = true;
            }
            else if (!local.declared)
            {
                out += fmt::format("{}{}{};\n", indent, type, name);
                local.declared = true;
            }
        };
        for (uint32_t reg = 0; reg < 32u; ++reg)
        {
            simple(m_fpr[reg], uses.fpr[reg], "float ", fmt::format("f{}_", reg), fmt::format("ctx->f[{}]", reg));
            simple(m_vf[reg], uses.vf[reg], "__m128 ", fmt::format("v{}_", reg), fmt::format("ctx->vu0_vf[{}]", reg));
        }
        simple(m_facc, uses.facc, "float ", "facc_", "ctx->f_acc");
        simple(m_vacc, uses.vacc, "__m128 ", "vacc_", "ctx->vu0_acc");
        simple(m_condition, uses.condition, "bool ", "fcc_", "(ctx->fcr31 & 0x800000u) != 0u");
    }

    void RegisterCache::commit(const Uses &uses)
    {
        for (uint32_t reg = 1; reg < 32u; ++reg)
        {
            const Uses::Gpr &use = uses.gpr[reg];
            if (use.low.write)
            {
                m_low[reg].valid = m_low[reg].dirty = true;
                m_wide[reg].valid = false;
            }
            if (use.wide.write)
            {
                m_wide[reg].valid = m_wide[reg].dirty = true;
                m_low[reg].valid = m_low[reg].dirty = false;
            }
        }
        const auto simple = [](Local &local, const Uses::Use &use)
        {
            if (use.write)
                local.valid = local.dirty = true;
        };
        for (uint32_t reg = 0; reg < 32u; ++reg)
        {
            simple(m_fpr[reg], uses.fpr[reg]);
            simple(m_vf[reg], uses.vf[reg]);
        }
        simple(m_facc, uses.facc);
        simple(m_vacc, uses.vacc);
        simple(m_condition, uses.condition);
    }

    bool RegisterCache::rewrite(const std::string &code, uint32_t pcTag, bool conditionalWrite, std::string_view indent, std::string &out)
    {
        Uses uses;
        std::string text;
        constexpr std::string_view kCompareHead = "ctx->fcr31 = (";
        if (code.starts_with(kCompareHead) && code.ends_with(kCompareTail))
        {
            text = "fcc_ = (" + scan(code, kCompareHead.size(), code.size() - kCompareTail.size(), pcTag, uses) + ");";
            uses.condition.write = true;
        }
        else if (code == "ctx->fcr31 &= ~0x800000;")
        {
            text = "fcc_ = false;";
            uses.condition.write = true;
        }
        else
        {
            text = scan(code, 0, code.size(), pcTag, uses);
        }
        if (uses.unknown)
            return false;

        if (uses.fcr31 && m_condition.dirty)
        {
            out += fmt::format("{}ctx->fcr31 = (ctx->fcr31 & ~0x800000u) | ((uint32_t)fcc_ << 23);\n", indent);
            m_condition.dirty = false;
        }
        if (uses.fcr31)
            m_condition.valid = false;
        load(uses, conditionalWrite, indent, out);
        commit(uses);
        if (!text.empty())
        {
            out += indent;
            for (const char c : text)
            {
                out.push_back(c);
                if (c == '\n')
                    out += indent;
            }
            out.push_back('\n');
        }
        return true;
    }

    std::string RegisterCache::expression(const std::string &code, std::string_view indent, std::string &out)
    {
        Uses uses;
        std::string text;
        if (code == "(ctx->fcr31 & 0x800000)" || code == "!(ctx->fcr31 & 0x800000)")
        {
            uses.condition.read = true;
            text = code[0] == '!' ? "!fcc_" : "fcc_";
        }
        else
        {
            text = scan(code, 0, code.size(), 0u, uses);
        }
        load(uses, false, indent, out);
        return text;
    }

    std::string RegisterCache::flush(std::string_view indent)
    {
        std::string out;
        for (uint32_t reg = 1; reg < 32u; ++reg)
        {
            if (m_wide[reg].dirty)
            {
                needWide(reg, indent, out);
                out += fmt::format("{}ctx->r[{}] = q{}_;\n", indent, reg, reg);
            }
            else if (m_low[reg].dirty)
            {
                out += fmt::format("{}PS2X_GPR64(ctx, {}) = g{}_;\n", indent, reg, reg);
            }
            m_wide[reg].dirty = m_low[reg].dirty = false;
        }
        for (uint32_t reg = 0; reg < 32u; ++reg)
        {
            if (m_fpr[reg].dirty)
                out += fmt::format("{}ctx->f[{}] = f{}_;\n", indent, reg, reg);
            if (m_vf[reg].dirty)
                out += fmt::format("{}ctx->vu0_vf[{}] = v{}_;\n", indent, reg, reg);
            m_fpr[reg].dirty = m_vf[reg].dirty = false;
        }
        if (m_facc.dirty)
            out += fmt::format("{}ctx->f_acc = facc_;\n", indent);
        if (m_vacc.dirty)
            out += fmt::format("{}ctx->vu0_acc = vacc_;\n", indent);
        if (m_condition.dirty)
            out += fmt::format("{}ctx->fcr31 = (ctx->fcr31 & ~0x800000u) | ((uint32_t)fcc_ << 23);\n", indent);
        m_facc.dirty = m_vacc.dirty = m_condition.dirty = false;
        return out;
    }

    void RegisterCache::forget()
    {
        const auto clear = [](Local &local)
        { local.valid = local.dirty = false; };
        for (uint32_t reg = 0; reg < 32u; ++reg)
        {
            clear(m_low[reg]);
            clear(m_wide[reg]);
            clear(m_fpr[reg]);
            clear(m_vf[reg]);
        }
        clear(m_facc);
        clear(m_vacc);
        clear(m_condition);
    }
}
