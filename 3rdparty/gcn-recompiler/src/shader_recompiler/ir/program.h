// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include "shader_recompiler/frontend/instruction.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/ir/abstract_syntax_list.h"
#include "shader_recompiler/ir/basic_block.h"

namespace Shader::IR {

// PS4Recomp (passes/lane_slot.h): an LDS write to the lane's own slot, stride * lane + offset
struct LaneSlot {
    u32 stride = 0; // bytes between the slots of neighbouring lanes
    u32 offset = 0; // of lane 0's slot
    u32 width = 0;  // bytes written
};

struct Program {
    explicit Program(Info& info_) : info{info_} {}

    AbstractSyntaxList syntax_list;
    BlockList blocks;
    BlockList post_order_blocks;
    std::vector<Gcn::GcnInst> ins_list;
    u32 next_reg_index{};
    // PS4Recomp (predicate_wave64_pass.cpp): merge blocks of the ifs and loops that run in
    // predicated mode. Every invocation of the workgroup runs their blocks (outside the real
    // branches nested in them).
    std::unordered_set<const Block*> predicated_merges;
    // PS4Recomp (predicate_wave64_pass.cpp): the blocks of predicated ifs and loops (outside the
    // branches nested in them), and their ballots that stay per subgroup (no exchange needed)
    std::unordered_set<const Block*> predicated_blocks;
    // merge blocks of the real branches nested in predicated code (masked branches on the wave
    // predicate and branches on P && cond): not taken by every invocation
    std::unordered_set<const Block*> branch_merges;
    std::unordered_set<const Inst*> subgroup_ballots;
    // PS4Recomp: the per-lane bits of 64-bit scalar masks (SGPR pairs, VCC, copies of EXEC) that
    // InverseBallotEliminationPass carries through phis (`lane_mask_phis`, until
    // LowerPhisToRegsPass), then the virtual registers that hold them (VirtualReg::Key; also those
    // SsaRepairPass and predicate_wave64_pass.cpp's loop results add, lane_mask_bits.h). They are
    // the wave's scalar state: predicate_wave64_pass.cpp writes them for the whole wave.
    std::unordered_set<const Inst*> lane_mask_phis;
    std::unordered_set<u64> scalar_mask_vregs;
    // PS4Recomp: the pool the program's blocks come from, for passes on the structured program that
    // add blocks (predicate_wave64_pass.cpp real loops); null where no pass may add any
    Common::ObjectPool<Block>* block_pool{};
    // PS4Recomp (Profile::wave64_real_loops): LDS writes of predicated code that go to their lane's
    // own slot (passes/lane_slot.h), written once instead of once per half; SharedMemoryBarrierPass
    // leaves out the barrier between two of them that no two lanes share a byte of
    std::unordered_map<const Inst*, LaneSlot> lane_slot_writes;
    Info& info;
};

void DumpProgram(const Program& program, const Info& info, const std::string& type = "");

} // namespace Shader::IR
