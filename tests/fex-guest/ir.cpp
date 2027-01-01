// SPDX-License-Identifier: MIT
#include <Interface/IR/Passes/UmeshuGuestPass.h>
#include <cassert>
#include <cstdio>

namespace FEXCore::Allocator {
void* malloc(size_t size) { return ::malloc(size); }
void free(void* ptr) { ::free(ptr); }
}

namespace FEXCore::IR {
#define IROP_REG_CLASSES_IMPL
#define IROP_GETRAARGS_IMPL
#include <FEXCore/IR/IRDefines.inc>

void check_lowering(bool mode64) {
    FEXCore::Utils::PooledAllocatorMalloc pool;
    IREmitter e(pool, true);
    e.ReownOrClaimBuffer();
    auto h = e._IRHeader(e.Invalid(), 0x400000, 0, 1, 0);
    auto block = e.CreateCodeNode(true);
    e.SetCurrentCodeBlock(block);
    h.first->Blocks = e.WrapNode(block);
    auto width = mode64 ? OpSize::i64Bit : OpSize::i32Bit;
    auto g = e._Constant(0x7ffe0000);
    auto index = e._Constant(3);
    auto effective = e._Add(width, g, index);
    auto load = e._LoadMemGPR(OpSize::i32Bit, g);
    auto tso = e._LoadMemTSO(RegClass::GPR, OpSize::i64Bit, effective, e._Constant(-3), OpSize::i8Bit, MemOffsetType::SXTX, 1);
    auto vector = e._LoadMemFPR(OpSize::i128Bit, effective, load, OpSize::i8Bit, MemOffsetType::UXTW, 4);
    auto atomic = e._CAS(OpSize::i32Bit, index, load, effective);
    auto stores = e._StoreMemPair(RegClass::GPR, OpSize::i32Bit, index, load, g, 32);
    auto validate = e._ValidateCode(load, g, 11);
    auto internal = e._FormContextAddress(OpSize::i64Bit, index, 16);
    auto x87 = e._LoadMemFPR(OpSize::i128Bit, internal);
    auto table = e._LoadContextGPRIndexed(index, OpSize::i64Bit, offsetof(Core::CPUState, segment_arrays), 8);
    auto segment = e._LoadMemGPR(OpSize::i64Bit, table, index, OpSize::i8Bit, MemOffsetType::UXTW, 1);
    auto next = e.CreateNewCodeBlockAfter(block);
    e.SetCurrentCodeBlock(next);
    auto data = e._LoadMemGPR(OpSize::i16Bit, e._Constant(0x12345678));
    UmeshuGuestPass(mode64).Run(&e);

    auto translated = [&](OrderedNodeWrapper arg, unsigned bytes, bool write = false) {
        auto op = e.GetOpHeader(arg);
        assert(op->Op == OP_UMESHUADDRESS && op->Size == OpSize::i64Bit);
        auto address = op->C<IROp_UmeshuAddress>();
        assert(address->Bytes == bytes && address->Write == write);
        return e.GetOpHeader(address->Addr);
    };
    assert(translated(load.first->Addr, 4) == &g.first->Header);
    assert(translated(tso.first->Addr, 8)->Size == width && tso.first->Offset.IsInvalid());
    assert(translated(vector.first->Addr, 16)->Op == OP_ADDSHIFT && vector.first->Offset.IsInvalid());
    assert(translated(atomic.first->Addr, 4, true) == &effective.first->Header);
    assert(translated(stores.first->Addr, 8, true)->Size == width && stores.first->Offset == 0);
    assert(translated(validate.first->Address, 11) == &g.first->Header);
    assert(translated(data.first->Addr, 2)->Op == OP_CONSTANT);
    assert(e.GetOpHeader(x87.first->Addr) == &internal.first->Header);
    assert(e.GetOpHeader(segment.first->Addr) == &table.first->Header);
    assert(e.GetOpHeader(e.WrapNode(effective))->Op == OP_ADD);
    unsigned count = 0;
    auto ir = e.ViewIR();
    for (auto [b, header] : ir.GetBlocks()) {
        for (auto [node, op] : ir.GetCode(b)) count += op->Op == OP_UMESHUADDRESS;
    }
    assert(count == 7);
    std::printf("IR lowering: %u-bit guest passed\n", mode64 ? 64 : 32);
}
} // namespace FEXCore::IR
