// SPDX-License-Identifier: MIT
// Regression test for FEXCore _GuestOpcode RIP-map emission (patch 0010):
// verifies OpDispatchBuilder::CanHaveSideEffects() against the real patched
// X86Tables entries (MOV moffs, PUSHF, MASKMOV*, VMASKMOVDQU, pure ops) and
// ModRM *Relocation operand kinds.
#include <Interface/Core/OpcodeDispatcher.h>
#include <Interface/Core/X86Tables/X86Tables.h>
#include <cassert>
#include <cstdio>

void check_side_effects() {
    using namespace FEXCore::X86Tables;
    using OpType = DecodedOperand::OpType;
    using FEXCore::IR::OpDispatchBuilder;

    // 1. 0xA0..0xA3 (MOV moffs) in both 32-bit and 64-bit modes, across literal operand kinds.
    for (unsigned opcode : {0xA0u, 0xA1u, 0xA2u, 0xA3u}) {
        const auto& entry = BaseOps[opcode];
        assert(entry.Type == TYPE_ARCH_DISPATCHER && entry.OpcodeDispatcher.Indirect != nullptr);
        for (int mode64 = 0; mode64 < 2; ++mode64) {
            const auto& info = entry.OpcodeDispatcher.Indirect[mode64];
            assert((info.Flags & InstFlags::FLAGS_MEM_OFFSET) != 0);
            assert((info.Flags & InstFlags::FLAGS_DEBUG_MEM_ACCESS) != 0);

            for (OpType lit_type : {OpType::Nothing, OpType::Literal, OpType::LiteralRelocation, OpType::LiteralPatchable}) {
                DecodedInst inst{};
                inst.Dest.Type = (opcode == 0xA2u || opcode == 0xA3u) ? lit_type : OpType::GPR;
                inst.Src[0].Type = (opcode == 0xA0u || opcode == 0xA1u) ? lit_type : OpType::GPR;
                assert(OpDispatchBuilder::CanHaveSideEffects(&info, &inst));

                // FLAGS_MEM_OFFSET alone must also trigger CanHaveSideEffects even without FLAGS_DEBUG_MEM_ACCESS.
                X86InstInfo mem_offset_only = info;
                mem_offset_only.Flags &= ~InstFlags::FLAGS_DEBUG_MEM_ACCESS;
                assert(OpDispatchBuilder::CanHaveSideEffects(&mem_offset_only, &inst));
            }
        }
    }

    // 2. 0x9C (PUSHF) implicitly writes to stack memory.
    {
        const auto& info = BaseOps[0x9C];
        assert((info.Flags & InstFlags::FLAGS_DEBUG_MEM_ACCESS) != 0);
        DecodedInst inst{};
        assert(OpDispatchBuilder::CanHaveSideEffects(&info, &inst));
    }

    // 3. 0F F7 (MASKMOVQ), 66 0F F7 (MASKMOVDQU), and VEX 66 0F F7 (VMASKMOVDQU) write via implicit [RDI/EDI].
    {
        const auto& maskmovq = SecondBaseOps[0xF7];
        const auto& maskmovdqu = OpSizeModOps[0xF7];
        constexpr unsigned vex_66_0f_f7 = ((1u - 1u) << 10) | (0b01u << 8) | 0xF7u;
        const auto& vmaskmovdqu = VEXTableOps[vex_66_0f_f7];
        const auto& vmaskmovdqu_128 = VEXTableOps_AVX128[vex_66_0f_f7];

        for (const X86InstInfo* info : {&maskmovq, &maskmovdqu, &vmaskmovdqu, &vmaskmovdqu_128}) {
            assert((info->Flags & InstFlags::FLAGS_DEBUG_MEM_ACCESS) != 0);
            DecodedInst inst{};
            inst.Dest.Type = OpType::GPR;
            inst.Src[0].Type = OpType::GPR;
            assert(OpDispatchBuilder::CanHaveSideEffects(info, &inst));
        }
    }

    // 4. All memory and *Relocation ModRM operands must return true in every operand slot.
    {
        X86InstInfo plain_info{"PLAIN", TYPE_INST, InstFlags::FLAGS_MODRM, 0, {}};
        for (OpType mem_type : {
                 OpType::GPRDirect,
                 OpType::GPRIndirect,
                 OpType::GPRIndirectRelocation,
                 OpType::RIPRelative,
                 OpType::RIPRelativeRelocation,
                 OpType::SIB,
                 OpType::SIBRelocation,
             }) {
            for (int slot = 0; slot < 4; ++slot) {
                DecodedInst inst{};
                if (slot == 0) inst.Dest.Type = mem_type;
                else inst.Src[slot - 1].Type = mem_type;
                assert(OpDispatchBuilder::CanHaveSideEffects(&plain_info, &inst));
            }
        }
    }

    // 5. Pure register/immediate ops must return false (NOP, ADD r, imm, MOV r, imm).
    {
        DecodedInst nop_inst{};
        assert(!OpDispatchBuilder::CanHaveSideEffects(&BaseOps[0x90], &nop_inst));

        for (OpType imm_type : {OpType::Literal, OpType::LiteralRelocation, OpType::LiteralPatchable}) {
            DecodedInst add_inst{};
            add_inst.Dest.Type = OpType::GPR;
            add_inst.Src[0].Type = imm_type;
            assert(!OpDispatchBuilder::CanHaveSideEffects(&BaseOps[0x05], &add_inst));

            DecodedInst mov_inst{};
            mov_inst.Dest.Type = OpType::GPR;
            mov_inst.Src[0].Type = imm_type;
            assert(!OpDispatchBuilder::CanHaveSideEffects(&BaseOps[0xB8], &mov_inst));
        }
    }

    std::printf("FEXCore CanHaveSideEffects: MOV moffs, PUSHF, MASKMOV*, relocations and pure ops passed\n");
}
