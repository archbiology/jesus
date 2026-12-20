// -------------------------------------------------------------------------
// This file handles arithmetic directly in the loop body, inside a method
// or at the top level. For example:
//  total = total + i * 0.5.
//
// AVX2 computes four values, then adds them to the double total in loop
// order. The expression has NO method call.
//
// x86_simd_floating_loop_sum.cpp handles nested loops that add up results
// from independent method calls, such as total = total + method(x, y).
// -------------------------------------------------------------------------

#include "x86_assembler.hpp"

#include <array>
#include <iostream>

#include "optimizer/loop_parallelizer/double_sum_plan.hpp"

namespace jit
{
namespace
{

constexpr auto laneCount = DoubleSumPlan::laneCount;
// -----------------------------------------------------------------------
// Slot zero holds the indices. Slots 1 through 11 hold expression results.
// YMM5 through YMM15 hold these results. Registers 0 through 4 hold the
// indices, step, running total and input values.
// -----------------------------------------------------------------------
constexpr auto registerForSlot(unsigned slot)
{
    return asmjit::x86::ymm(slot == 0 ? SumLoopRegisters::index : SumLoopRegisters::firstTemporary + slot - 1);
}

} // namespace

bool X86Assembler::canEmitDoubleSum(const DoubleSumPlan &plan) const
{
    // ----------------------------------------------------------------
    // Each result calculated along the way gets its own register. When
    // there are too few registers, we run one loop iteration at a time
    // because this code has nowhere else to keep the extra results.
    // ----------------------------------------------------------------
    return !noSimd && supportsAvx2() && plan.tempSlotCount <= (SumLoopRegisters::temporaryCount + 1);
}

bool X86Assembler::emitDoubleSum(const DoubleSumPlan &plan)
{
    using namespace asmjit::x86;

    // -------------------------------------------------------------------
    // Leave the scalar loop available on unsupported CPUs, with --no-simd,
    // or when the expression needs more temporary registers than we have.
    // -------------------------------------------------------------------
    if (!canEmitDoubleSum(plan))
        return false;

    const auto &loop = plan.loopDetails;
    constexpr auto indices = registerForSlot(0);
    constexpr auto indexStep = ymm(SumLoopRegisters::indexStep); // YMM1
    constexpr auto total = xmm(SumLoopRegisters::total);
    constexpr auto leftConstant = ymm(SumLoopRegisters::leftConstant);
    constexpr auto rightConstant = ymm(SumLoopRegisters::rightConstant);
    constexpr auto laneToAdd = xmm(SumLoopRegisters::rightConstant);
    constexpr auto remainingBatches = ecx;
    const auto fullBatches = loop.iterationCount / laneCount;
    const auto remainingLanes = loop.iterationCount % laneCount;
    const auto indexOffsets = assembler->new_label();
    const auto afterConstants = assembler->new_label();

    if (printIr)
        std::cerr << "[JIT] vectorized double sum with four AVX2 lanes\n";

    const auto loadDouble = [&](Vec destination, double value)
    {
        // mov -> Copy the double’s 64-bit representation into RAX.
        assembler->mov(rax, std::bit_cast<std::uint64_t>(value));
        // vmovq -> Transfer those same 64 bits to the low half of the XMM register.
        assembler->vmovq(destination, rax);
    };

    const auto broadcastDouble = [&](Vec destination, double value)
    {
        const auto lowHalf = xmm(destination.id());
        loadDouble(lowHalf, value);
        // vbroadcastsd -> Copy the low double into all four destination lanes.
        assembler->vbroadcastsd(destination, lowHalf);
    };

    const auto loadOperand = [&](const FloatingSimdOperand &operand, Vec constantRegister) -> Vec
    {
        if (!operand.isConstant)
            return registerForSlot(operand.slot);

        broadcastDouble(constantRegister, operand.constant);
        return constantRegister;
    };

    // ---------------------------------------------------------------------
    // Add each lane's value to total, in the original loop iteration order
    // ---------------------------------------------------------------------
    const auto addBatchValuesToTotal = [&](unsigned activeLanes)
    {
        for (const auto &operation : plan.operations)
        {
            const auto left = loadOperand(operation.left, leftConstant);
            const auto destination = registerForSlot(operation.resultSlot);

            // ------------------------------------------------------
            // A copy has just one input. Only arithmetic reads both.
            // ------------------------------------------------------
            if (operation.operation == FloatingSimdOperation::Copy)
            {
                // vmovapd -> Copy all four doubles from left to destination.
                assembler->vmovapd(destination, left);
                continue;
            }

            const auto right = loadOperand(operation.right, rightConstant);
            switch (operation.operation)
            {
            case FloatingSimdOperation::Copy:
                break;
            case FloatingSimdOperation::Add:
                // vaddpd -> Add left and right separately in each lane.
                assembler->vaddpd(destination, left, right);
                break;
            case FloatingSimdOperation::Subtract:
                // vsubpd -> Subtract right from left separately in each lane.
                assembler->vsubpd(destination, left, right);
                break;
            case FloatingSimdOperation::Multiply:
                // vmulpd -> Multiply left by right separately in each lane.
                assembler->vmulpd(destination, left, right);
                break;
            case FloatingSimdOperation::Divide:
                // vdivpd -> Divide left by right separately in each lane.
                assembler->vdivpd(destination, left, right);
                break;
            }
        }

        // --------------------------------------------------------------
        // Add each value to the same total, starting with lane zero.
        // Adding lanes together first would change when rounding happens.
        // --------------------------------------------------------------
        const auto values = loadOperand(plan.valueToAdd, leftConstant);
        const auto firstTwoValues = xmm(values.id());
        // vaddsd -> Add lane 0 to the running total.
        assembler->vaddsd(total, total, firstTwoValues);

        // ------------------------------------------------------------------
        // The SIMD batch has four lanes, but the final batch may have fewer
        // than four loop iterations. Adding unused lanes would change the
        // total by including values that the original loop never calculated.
        // Add lane 1 only when at least two iterations are valid.
        // ------------------------------------------------------------------
        if (activeLanes >= 2)
        {
            // vpermilpd -> Put lane 1 in the low position so vaddsd can read it.
            assembler->vpermilpd(laneToAdd, firstTwoValues, 1);
            // vaddsd -> Add lane 1 to the running total.
            assembler->vaddsd(total, total, laneToAdd);
        }

        // ------------------------------------------------------------------
        // Add lane 2 if the batch contains at least three valid iterations.
        // ------------------------------------------------------------------
        if (activeLanes >= 3)
        {
            // vextractf128 -> Copy lanes 2 and 3 into the low and high positions of laneToAdd.
            assembler->vextractf128(laneToAdd, values, 1);
            // vaddsd -> Add lane 2 to the running total.
            assembler->vaddsd(total, total, laneToAdd);

            // --------------------------------------------------
            // Add lane 3 only when all four iterations are valid.
            // --------------------------------------------------
            if (activeLanes == laneCount)
            {
                // vpermilpd -> Move lane 3 from the high position to the low position.
                assembler->vpermilpd(laneToAdd, laneToAdd, 1);
                // vaddsd -> Add lane 3 to the running total.
                assembler->vaddsd(total, total, laneToAdd);
            }
        }
    };

    loadDouble(total, plan.initialAccumulatorValue);

    // ---------------------------------------------------------------
    // Convert the integer loop index to double for SIMD calculations.
    // Doubles can represent every 32-bit integer exactly, so no index precision is lost
    // ---------------------------------------------------------------
    broadcastDouble(indices, loop.initialIndex);
    // vaddpd -> Add [0, 1, 2, 3] to the starting index in each lane.
    assembler->vaddpd(indices, indices, ymmword_ptr(indexOffsets));

    // -------------------------------------------------------------
    // Process all complete batches of four loop iterations, if any.
    // -------------------------------------------------------------
    if (fullBatches != 0)
    {
        const auto batchStart = assembler->new_label();
        broadcastDouble(indexStep, laneCount);
        // mov -> Initialize the runtime counter with the number of full batches.
        assembler->mov(remainingBatches, fullBatches);
        assembler->bind(batchStart);
        addBatchValuesToTotal(laneCount);
        // vaddpd -> Advance all four indices by four for the next batch.
        assembler->vaddpd(indices, indices, indexStep);
        // sub -> Count one completed batch and set the zero flag if none remain.
        assembler->sub(remainingBatches, 1);
        // jnz -> Jump back to batchStart if the counter is still nonzero.
        assembler->jnz(batchStart);
    }

    // --------------------------------------------------------------
    // Run a last batch only when the loop has unprocessed iterations.
    // --------------------------------------------------------------
    if (remainingLanes != 0)
        addBatchValuesToTotal(remainingLanes);

    // ---------------------------------------------------------------------
    // Save the final total in the memory location reserved for the result.
    // Clear the upper halves of the YMM registers before returning to code
    // that may use the older XMM instructions.
    // ---------------------------------------------------------------------
    // vmovsd -> Store the low double from total in the first operand stack slot.
    assembler->vmovsd(asmjit::x86::qword_ptr(rsp, 0), total);
    // vzeroupper -> Clear the upper 128 bits of the vector registers before returning to scalar code.
    assembler->vzeroupper();

    // ------------------------------------------------------------------
    // Jump over the constant values so the CPU does not execute them as
    // instructions. The SIMD loop uses these four offsets to calculate
    // the index of each lane: 0, 1, 2, and 3.
    // ------------------------------------------------------------------
    // jmp -> Continue at afterConstants, past the embedded offsets.
    assembler->jmp(afterConstants);
    constexpr std::array<double, laneCount> offsets{0.0, 1.0, 2.0, 3.0};
    assembler->bind(indexOffsets);
    assembler->embed(offsets.data(), sizeof(offsets));
    assembler->bind(afterConstants);

    // ---------------------------------------------------------------------
    // Store the final accumulator value.
    // When the loop is inside a method, the accumulator is a local variable.
    // Its updated value is stored in the method's local variable slot.
    // ---------------------------------------------------------------------
    const Slot doubleSlot{JitValueType::Double};
    if (loop.scope == CountedSumScope::MethodLocals)
        return emitStoreLocalFromOperandStack(loop.accumulatorSlot, doubleSlot);

    // -----------------------------------------------------------------
    // Store the final accumulator and index values as global variables.
    // -----------------------------------------------------------------
    emitPushAndStoreGlobal(loop.accumulatorSlot, doubleSlot);

    // --------------------------------------------------------
    // Calculate the index value after the last loop iteration.
    // --------------------------------------------------------
    const auto finalIndex = static_cast<std::uint32_t>(loop.initialIndex) + loop.iterationCount;
    // mov -> Store the final 32-bit index in the first operand stack slot.
    mov(jit::dword_ptr(RSP, 0), finalIndex);

    return emitPushAndStoreGlobal(loop.indexSlot, Slot{JitValueType::Int});
}

} // namespace jit
