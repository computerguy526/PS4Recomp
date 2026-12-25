// SPDX-FileCopyrightText: Copyright 2026 PS4Recomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// PS4Recomp (Profile::wave64_real_loops): LDS writes of a 64-thread workgroup (one wave) whose address
// is the lane's own slot: stride * L + offset, where L is the GCN lane index (0..63) and stride and
// offset are constants. L is recognized as
//   - the local invocation index (masked with 63 or not: the workgroup has 64 invocations), and
//   - v_mbcnt_lo + v_mbcnt_hi over the full mask of the wave (a ballot of `true` where every
//     invocation runs it, so its 64 bits are set, or the constant -1): the number of lanes below
//     the lane, which is L.
// Two lanes never write the same byte with such a write when its width is at most the stride, so it
// needs no order between the two halves of the wave (predicate_wave64_pass.cpp WriteSharedInHalves),
// and two such writes with no read between need no barrier between them when no lane's slot of one
// meets another lane's slot of the other (SlotsDisjoint; SharedMemoryBarrierPass).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include "shader_recompiler/ir/basic_block.h"
#include "shader_recompiler/ir/program.h"
#include "shader_recompiler/ir/value.h"

namespace Shader::Optimization {

using LaneSlot = IR::LaneSlot;

// The address as lo * min(L, 32) + hi * max(L - 32, 0) + c (both terms make L when lo == hi).
struct LaneLinear {
    int64_t lo = 0, hi = 0, c = 0;
};

// `full_mask(ballot)`: whether a Ballot gives the full mask of the wave (decided by the caller, who
// knows where it runs).
inline std::optional<LaneLinear> LaneLinearOf(const IR::Value& value,
                                              const std::function<bool(const IR::Inst&)>& full_mask,
                                              int depth = 0) {
    if (value.IsImmediate()) {
        if (value.Type() != IR::Type::U32) {
            return std::nullopt;
        }
        return LaneLinear{0, 0, int64_t(value.U32())};
    }
    if (depth > 16) {
        return std::nullopt;
    }
    const IR::Inst* const inst = value.Inst();
    const auto arg = [&](size_t i) { return LaneLinearOf(inst->Arg(i), full_mask, depth + 1); };
    const auto bounded = [](const LaneLinear& l) {
        return l.lo >= 0 && l.hi >= 0 && l.c >= 0 && l.lo <= 4096 && l.hi <= 4096 && l.c <= 65536;
    };
    switch (inst->GetOpcode()) {
    case IR::Opcode::GetAttributeU32:
        if (inst->Arg(0).Attribute() == IR::Attribute::LocalInvocationIndex) {
            return LaneLinear{1, 1, 0}; // the caller made sure the workgroup is one wave
        }
        return std::nullopt;
    case IR::Opcode::BitwiseAnd32: {
        // L & 63 = L
        for (size_t i = 0; i < 2; ++i) {
            const IR::Value mask = inst->Arg(1 - i);
            if (mask.IsImmediate() && mask.U32() == 63u) {
                const auto l = arg(i);
                if (l && l->lo == 1 && l->hi == 1 && l->c == 0) {
                    return l;
                }
            }
        }
        return std::nullopt;
    }
    case IR::Opcode::IAdd32: {
        const auto a = arg(0), b = arg(1);
        if (!a || !b) {
            return std::nullopt;
        }
        const LaneLinear r{a->lo + b->lo, a->hi + b->hi, a->c + b->c};
        return bounded(r) ? std::optional{r} : std::nullopt;
    }
    case IR::Opcode::ShiftLeftLogical32:
    case IR::Opcode::IMul32: {
        for (size_t i = 0; i < 2; ++i) {
            const IR::Value k = inst->Arg(1 - i);
            if (!k.IsImmediate() || (inst->GetOpcode() == IR::Opcode::ShiftLeftLogical32 && i != 0)) {
                continue;
            }
            const int64_t f = inst->GetOpcode() == IR::Opcode::IMul32 ? int64_t(k.U32())
                              : k.U32() < 16                          ? int64_t(1) << k.U32()
                                                                      : int64_t(-1);
            const auto l = arg(i);
            if (f < 0 || !l) {
                return std::nullopt;
            }
            const LaneLinear r{l->lo * f, l->hi * f, l->c * f};
            return bounded(r) ? std::optional{r} : std::nullopt;
        }
        return std::nullopt;
    }
    case IR::Opcode::MaskedBitCount32: {
        // v_mbcnt of a full half: min(L, 32) (lo) or max(L - 32, 0) (hi), plus the addend
        const IR::Value mask = inst->Arg(0);
        const bool hi = inst->Arg(2).U1();
        const auto addend = arg(1);
        if (!addend) {
            return std::nullopt;
        }
        LaneLinear r = *addend;
        (hi ? r.hi : r.lo) += 1;
        if (mask.IsImmediate()) {
            // v_mbcnt_lo/hi v, -1, ...: every bit of the half
            return mask.U32() == ~0u && bounded(r) ? std::optional{r} : std::nullopt;
        }
        const IR::Inst* const extract = mask.Inst();
        if (extract->GetOpcode() != IR::Opcode::CompositeExtractU32x2 || !extract->Arg(1).IsImmediate() ||
            extract->Arg(1).U32() != (hi ? 1u : 0u) || extract->Arg(0).IsImmediate()) {
            return std::nullopt;
        }
        const IR::Inst* const unpack_inst = extract->Arg(0).Inst();
        if (unpack_inst->GetOpcode() != IR::Opcode::UnpackUint2x32 || unpack_inst->Arg(0).IsImmediate()) {
            return std::nullopt;
        }
        const IR::Inst* const ballot = unpack_inst->Arg(0).Inst();
        if (ballot->GetOpcode() != IR::Opcode::Ballot || !full_mask(*ballot)) {
            return std::nullopt;
        }
        return bounded(r) ? std::optional{r} : std::nullopt;
    }
    default:
        return std::nullopt;
    }
}

// The slot of an address (`width` bytes written), or nullopt when it is not provably the lane's own.
inline std::optional<LaneSlot> LaneSlotOf(const IR::Value& address, u32 width,
                                          const std::function<bool(const IR::Inst&)>& full_mask) {
    const auto l = LaneLinearOf(address, full_mask);
    if (!l || l->lo != l->hi || l->lo <= 0 || l->lo < int64_t(width)) {
        return std::nullopt;
    }
    return LaneSlot{u32(l->lo), u32(l->c), width};
}

// Whether no lane's bytes of write `a` meet another lane's bytes of write `b` (lanes 0..63).
inline bool SlotsDisjoint(const LaneSlot& a, const LaneSlot& b) {
    for (int64_t la = 0; la < 64; ++la) {
        const int64_t a0 = la * a.stride + a.offset, a1 = a0 + a.width;
        for (int64_t lb = 0; lb < 64; ++lb) {
            if (la == lb) {
                continue;
            }
            const int64_t b0 = lb * b.stride + b.offset, b1 = b0 + b.width;
            if (a0 < b1 && b0 < a1) {
                return false;
            }
        }
    }
    return true;
}

} // namespace Shader::Optimization
