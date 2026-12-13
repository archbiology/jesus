#include "x86_assembler.hpp"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>

#include "optimizer/loop_parallelizer/integer_sum_plan.hpp"

namespace jit
{

namespace
{

// ----------------------------------------------------------
// YMM0          Eight current loop indices
// YMM1–YMM11    Intermediate expression results
// YMM12         Index increment for the next batch
// YMM13         Eight running lane totals
// YMM14–YMM15   Temp registers for literals and other things
// ----------------------------------------------------------
constexpr std::array tempRegisters{YMM1, YMM2, YMM3, YMM4, YMM5, YMM6, YMM7, YMM8, YMM9, YMM10, YMM11};

} // namespace

bool X86Assembler::canEmitIntegerSum(const IntegerSumPlan &plan) const
{
    return !std::getenv("JESUS_JIT_NO_SIMD") && supportsAvx2() && plan.operations.size() <= tempRegisters.size();
}

bool X86Assembler::emitIntegerSum(const IntegerSumPlan &plan)
{
    // ----------------------------------------------------------
    // One 256-bit YMM register holds eight 32-bit integer lanes.
    // ----------------------------------------------------------
    constexpr std::uint32_t laneCount = 8;

    if (!canEmitIntegerSum(plan))
        return false;

    const auto &loop = plan.loopDetails;
    constexpr auto indices = YMM0;
    constexpr auto indexStep = YMM12;
    constexpr auto laneTotals = YMM13;
    constexpr auto leftLiteral = YMM14;
    constexpr auto rightLiteral = YMM15;
    constexpr auto remainingBatches = ECX;
    constexpr auto result = EAX;
    const auto fullBatches = loop.iterationCount / laneCount;
    const auto remainingLanes = loop.iterationCount % laneCount;

    if (printIr)
        std::cerr << "[JIT] vectorized independent integer sum with eight AVX2 lanes\n";

    const auto broadcastInteger = [&](SimdRegister lanes, SimdRegister lowHalf, std::uint32_t bits)
    {
        mov(result, bits);
        vmovd(lowHalf, result);
        vpbroadcastd(lanes, lowHalf);
    };

    const auto loadOperand = [&](IntegerSumOperand operand, SimdRegister scratch, SimdRegister lowHalf) -> SimdRegister
    {
        switch (operand.kind)
        {
        case IntegerSumOperand::Kind::Index:
            return indices;

        case IntegerSumOperand::Kind::Temporary:
            return tempRegisters[operand.value];

        case IntegerSumOperand::Kind::Literal:
            broadcastInteger(scratch, lowHalf, operand.value);
            return scratch;
        }

        // unsuported operand kind
        std::abort();
    };

    const auto calculateTerms = [&]()
    {
        for (std::size_t operationIndex = 0; operationIndex < plan.operations.size(); ++operationIndex)
        {
            const auto &operation = plan.operations[operationIndex];
            const auto left = loadOperand(operation.left, leftLiteral, XMM14);
            const auto right = loadOperand(operation.right, rightLiteral, XMM15);
            const auto destination = tempRegisters[operationIndex];
            switch (operation.op)
            {
            case IntegerSumOperation::Operator::Add:
                vpaddd(destination, left, right);
                break;

            case IntegerSumOperation::Operator::Subtract:
                vpsubd(destination, left, right);
                break;

            case IntegerSumOperation::Operator::Multiply:
                vpmulld(destination, left, right);
                break;
            }
        }
        return loadOperand(plan.valueToAdd, leftLiteral, XMM14);
    };

    const auto indexOffsets = newJumpLabel();
    const auto lastBatchMask = newJumpLabel();
    const auto afterConstants = newJumpLabel();
    const auto batchStart = newJumpLabel();

    // Start eight consecutive iterations. For i = 3 the first batch
    // uses indices 3 through 10. Each full batch advances them by eight.
    broadcastInteger(indices, XMM0, static_cast<std::uint32_t>(loop.initialIndex));
    vmovupd(rightLiteral, indexOffsets);
    vpaddd(indices, indices, rightLiteral);
    vpxor(laneTotals, laneTotals, laneTotals);

    // A loop shorter than eight terms has no full batch to execute.
    if (fullBatches != 0)
    {
        broadcastInteger(indexStep, XMM12, laneCount);
        mov(remainingBatches, fullBatches);
        bind(batchStart);
        const auto terms = calculateTerms();
        vpaddd(laneTotals, laneTotals, terms);
        vpaddd(indices, indices, indexStep);
        sub(remainingBatches, 1);
        jnz(batchStart);
    }

    // The last batch may have fewer than eight valid indices. Integer
    // arithmetic can compute the extra terms safely, then mask them off.
    if (remainingLanes != 0)
    {
        const auto terms = calculateTerms();
        vmovupd(rightLiteral, lastBatchMask);
        vpand(leftLiteral, terms, rightLiteral);
        vpaddd(laneTotals, laneTotals, leftLiteral);
    }

    // Combine the two halves, then shift by two dwords and one dword
    // to accumulate all eight lanes into the lowest dword. Every add
    // wraps at 32 bits, just as the scalar sum does.
    vextracti128(XMM0, laneTotals);
    vpaddd(XMM0, XMM0, XMM13);
    vpsrldq(XMM1, XMM0, 2 * sizeof(std::uint32_t));
    vpaddd(XMM0, XMM0, XMM1);
    vpsrldq(XMM1, XMM0, sizeof(std::uint32_t));
    vpaddd(XMM0, XMM0, XMM1);
    vmovd(result, XMM0);
    add(result, plan.initialAcccumulatorValue);
    vzeroupper();

    // Jump past the inline data before resuming executable instructions.
    jmp(afterConstants);
    constexpr std::array<std::uint32_t, laneCount> offsets{0, 1, 2, 3, 4, 5, 6, 7};
    bind(indexOffsets);
    embed(offsets.data(), sizeof(offsets));

    // An all-ones dword keeps a term and a zero dword discards it.
    if (remainingLanes != 0)
    {
        std::array<std::uint32_t, laneCount> mask{};
        for (std::size_t lane = 0; lane < remainingLanes; ++lane)
            mask[lane] = std::numeric_limits<std::uint32_t>::max();

        bind(lastBatchMask);
        embed(mask.data(), sizeof(mask));
    }
    bind(afterConstants);

    // The ordinary write emitters consume their input from slot zero.
    const Slot intSlot{JitValueType::Int};
    mov(dword_ptr(RSP, 0), result);

    // ---------------------------------------------------------------
    // Only the total escapes a method. A top-level program can also read
    // i after the loop, so publish its first unprocessed value.
    // ---------------------------------------------------------------
    if (loop.scope == CountedSumScope::MethodLocals)
        return emitStoreLocalFromOperandStack(loop.accumulatorSlot, intSlot);

    emitPushAndStoreGlobal(loop.accumulatorSlot, intSlot);
    mov(dword_ptr(RSP, 0), static_cast<std::uint32_t>(loop.initialIndex) + loop.iterationCount);

    return emitPushAndStoreGlobal(loop.indexSlot, intSlot);
}

} // namespace jit
