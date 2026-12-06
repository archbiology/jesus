#include "x86_assembler.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <bit>
#include <cstdlib>
#include <iostream>

#include "optimizer/loop_parallelizer.hpp"

namespace jit
{

bool X86Assembler::emitSimdLoopSum(const SimdLoopPlan &plan)
{
    // --------------------------
    // Check if AVX2 is supported
    // --------------------------
    if (std::getenv("JESUS_JIT_NO_SIMD") || !supportsAvx2())
        return false;

    if (std::getenv("JESUS_JIT_DUMP"))
        std::cerr << "[JIT] vectorized independent floating-point calls with four AVX2 lanes\n";

    constexpr auto stackPointer = RSP;
    constexpr auto scalarResult = EAX;
    constexpr auto activeLaneBits = EAX;
    constexpr auto remainingRows = ECX;
    constexpr auto currentRowIndex = R10D;
    constexpr auto remainingColumns = EDX;
    constexpr auto firstLaneIndex = R11D;
    constexpr auto remainingRecurrenceSteps = R8D;

    constexpr auto rowIndices32 = XMM0;
    constexpr auto rowIndicesAsDoubles = YMM0;
    constexpr auto columnIndices32 = XMM0;
    constexpr auto columnIndicesAsDoubles = YMM0;
    constexpr auto leftOperand = YMM0;
    constexpr auto rightOperand = YMM1;
    constexpr auto exitMask = YMM0;
    constexpr auto activeLaneMask = YMM2;
    constexpr auto laneStepCounts = YMM3;
    constexpr auto lowerLaneStepCounts = XMM3;
    constexpr auto partialStepCounts = XMM0;
    constexpr auto shiftedStepCount = XMM1;

    const auto storeSimdResultVariable = [&]()
    {
        // ---------------------------------------------------------------
        // EAX holds the integer sum. Copy it to operand slot zero so the
        // ordinary local-store emitter can consume it.
        // ---------------------------------------------------------------
        mov(dword_ptr(stackPointer, 0), scalarResult);
        return emitStoreLocalFromOperandStack(plan.resultVariableSlot, Slot{JitValueType::Int});
    };

    // -----------------------------------------------------------------
    // Nothing needs to be calculated if either loop has zero iterations
    // or if the method performs zero calculation steps.
    // In these cases, the accumulator keeps its initial value.
    // -----------------------------------------------------------------
    const auto &body = plan.simdLoopBody;
    if (!plan.iterationCount || !body.iterationCount || !body.maxIterations)
    {
        // ------------------------------------------------------------------
        // Move the initial value to EAX (eax holds the result of a function)
        // And move it from EAX to the resultVariableSlot
        // ------------------------------------------------------------------
        mov(scalarResult, body.initialAccumulatorValue);
        return storeSimdResultVariable();
    }

    // ----------------------------------------------------------------------
    // A SIMD lane is one of the individual positions inside a SIMD vector.
    // With AVX2, a 256-bit vector can hold four double values (4 lanes)
    //      256 bits = 4 × 64 bits
    // ----------------------------------------------------------------------
    /** @brief 	Number of double values held in one AVX2 vector (4). */
    constexpr unsigned lanes = 4;

    /** @brief Memory needed to store four doubles (256 bits = 32 bytes). */
    constexpr unsigned bytesPerTemporarySlot = lanes * sizeof(double);

    /** @brief Total memory reserved for all temporary SIMD slots. */
    const auto tempStorageBytes = body.tempSlotCount * bytesPerTemporarySlot;

    /** @brief Label pointing to the four index offsets: {0, 1, 2, 3}. */
    const auto vectorIndexOffsets = newJumpLabel();

    /**
     * @brief Label pointing to the mask used when the last batch has fewer than four values.
     *
     * Suppose the loop has 10 iterations:
     *    Batch 1: 0, 1, 2, 3
     *    Batch 2: 4, 5, 6, 7
     *    Batch 3: 8, 9, unused, unused
     *
     * The mask prevents the two unused positions from contributing to the result.
    */
    const auto lastBatchMask = newJumpLabel();

    /** @brief Label marking the end of the generated SIMD code. */
    const auto simdLoopEnd = newJumpLabel();

    struct ConstantValue
    {
        /**
          * @brief The actual constant value, stored as its 64-bit representation.
          */
        std::uint64_t bits;

        /**
         * @brief The label marking where that constant is stored in the generated machine code.
         */
        JumpLabel label;
    };
    std::vector<ConstantValue> constantValues;

    // ------------------------------------------------------------------------
    // YMM0 and YMM1 are reserved for loading operands.
    // YMM2 holds the active-lane mask.
    // YMM3 holds the iteration counts.
    //
    // The remaining registers (YMM4–YMM15) can hold temporary slots.
    // Assign registers to the slots with the most accesses to reduce memory loads
    // and stores during recurrence execution.
    // ------------------------------------------------------------------------
    constexpr std::array recurrenceRegisters{
        YMM4, YMM5, YMM6, YMM7, YMM8, YMM9, YMM10, YMM11, YMM12, YMM13, YMM14, YMM15};

    // ------------------------------------------------------------
    // Count how many times each temporary slot is read or written.
    // ------------------------------------------------------------
    std::vector<unsigned int> slotAccessCounts(body.tempSlotCount);
    const auto countOperandRead = [&](FloatingSimdOperand operand)
    {
        if (!operand.isConstant)
            slotAccessCounts[operand.slot]++;
    };
    for (const auto *section : {&body.opsBeforeIfThenReturn, &body.opsAfterIfThenReturn})
    {
        for (const auto &instruction : *section)
        {
            slotAccessCounts[instruction.resultSlot]++;
            countOperandRead(instruction.left);

            if (instruction.operation != FloatingSimdOperation::Copy)
                // It's an arithmethic operation
                countOperandRead(instruction.right);
        }
    }
    countOperandRead(body.leftIfValue);
    countOperandRead(body.rightIfValue);

    // ----------------------------------------------------------
    // Associate each selected temporary slot with a YMM register.
    // Slots with more accesses receive registers first.
    // Slots without an assigned register continue to use memory.
    // ----------------------------------------------------------
    std::vector<std::optional<SimdRegister>> registerAssignedToSlot(body.tempSlotCount);
    for (const auto reg : recurrenceRegisters)
    {
        const auto mostUsed = std::max_element(slotAccessCounts.begin(), slotAccessCounts.end());

        if (mostUsed == slotAccessCounts.end() || *mostUsed == 0)
            break;

        registerAssignedToSlot[mostUsed - slotAccessCounts.begin()] = reg;
        *mostUsed = 0; // Set to zero so it not retrieved in the next iteration.
    }

    // ------------------------------------------------------------
    // Returns the memory address of a 256-bit SIMD temporary slot.
    //
    // Each SIMD slot stores one 256-bit vector (32 bytes).
    // The slot number determines its position relative to RSP:
    //
    //   simdSlot = 0 -> RSP +  0 bytes
    //   simdSlot = 1 -> RSP + 32 bytes
    //   simdSlot = 2 -> RSP + 64 bytes
    //   simdSlot = 3 -> RSP + 96 bytes
    //   ...
    //   simdSlot = n -> RSP + (n * 32) bytes
    // ------------------------------------------------------------
    const auto simd256BitSlotAddress = [&](unsigned int slot)
    {
        // --------------------------------------------------------
        // Address of a 256-bit slot (32 bytes).
        // Params:
        //   stackPointer: where the count starts
        //   slot * bytesPerTemporarySlot: calculates the byte offset of the requested SIMD slot.
        // --------------------------------------------------------
        return MemoryOperand(stackPointer, static_cast<MemoryOffset>(slot * bytesPerTemporarySlot));
    };

    /**
     * @brief Emits instructions to load an operand into a four-lane YMM register.
     *
     * If the operand is a constant, the same value is copied into all four lanes.
     *
     * If a YMM register is assigned to the slot, use that register directly.
     * Otherwise, load the slot's four values from memory into the destination register.
     */
    const auto emitLoadFourLaneOperand = [&](SimdRegister destinationRegister, FloatingSimdOperand operand)
    {
        if (!operand.isConstant)
        {
            // Then it's a slot.
            // ------------------------------------------------------------
            // If this slot already has a SIMD register assigned to it,
            // use that register instead of loading the values from memory.
            // ------------------------------------------------------------
            if (const auto reg = registerAssignedToSlot[operand.slot])
                return *reg;

            // -------------------------------------------------------------
            // vmovupd is an AVX instruction that copies 256 bits (4 doubles)
            // from memory into a YMM register.
            // -------------------------------------------------------------
            vmovupd(destinationRegister, simd256BitSlotAddress(operand.slot));
            return destinationRegister;
        }

        // ------------------------------------------------------------------------
        // Use the exact bits as the key so negative zero and NaNs remain distinct.
        // ------------------------------------------------------------------------
        const auto bits = std::bit_cast<std::uint64_t>(operand.constant);

        // -------------------------------------------
        // Retrieve the constant to retrieve its label
        // -------------------------------------------
        JumpLabel constantLabel;
        const ConstantValue *constant = nullptr;
        for (const auto &value : constantValues)
        {
            if (value.bits == bits)
            {
                constant = &value;
                break;
            }
        }

        if (constant)
        {
            constantLabel = constant->label;
        }
        else
        {
            constantLabel = newJumpLabel();
            constantValues.push_back(ConstantValue{bits, constantLabel});
        }

        // --------------------------------------------------------------------
        // Copy the SAME constant into all four 64-bit lanes of the destination register.
        //
        // If the constant is 3.14, the resulting register contains:
        //  | Lane | Value |
        //  |------|-------|
        //  | 0    | 3.14  |
        //  | 1    | 3.14  |
        //  | 2    | 3.14  |
        //  | 3    | 3.14  |
        //
        // Or seen horizontally:
        //  [3.14, 3.14, 3.14, 3.14]
        //
        // Why would we need this? Suppose we have a method like this:
        //    double calculate(double x){ return x * 2.0;}
        //
        // The four SIMD lanes might contain:
        //   | Lane | Input (`x`) | Constant | Result |
        //   |------|-------------|----------|--------|
        //   | 0    | 1.5         | 2.0      | 3.0    |
        //   | 1    | 3.0         | 2.0      | 6.0    |
        //   | 2    | 4.5         | 2.0      | 9.0    |
        //   | 3    | 6.0         | 2.0      | 12.0   |
        //
        // Before multiplication, vbroadcastsd creates this:
        //    YMM0 (input):     [1.5, 3.0, 4.5, 6.0]
        //    YMM1 (constant):  [2.0, 2.0, 2.0, 2.0]
        //
        // Then:
        //     vmulpd(leftOperand, leftOperand, rightOperand);
        //
        // Multiplies each position independently:
        //     YMM0 (result):   [3.0, 6.0, 9.0, 12.0]
        // --------------------------------------------------------------------
        vbroadcastsd(destinationRegister, constantLabel);
        return destinationRegister;
    };

    const auto storeFourLanesInTempSimdSlot = [&](unsigned slot, SimdRegister source)
    {
        // ---------------------------------------------
        //  If a YMM register is assigned to the slot,
        // copy the values directly into that register.
        // ---------------------------------------------
        if (const auto destination = registerAssignedToSlot[slot])
        {
            if (*destination != source)
                vmovapd(*destination, source);
        }
        // ----------------------------------------------------------------
        // Otherwise, stores the four values in the slot's memory location.
        // ----------------------------------------------------------------
        else
            vmovupd(simd256BitSlotAddress(slot), source);
    };

    /**
     * @brief Emits machine instructions for a sequence of floating-point SIMD operations.
     *
     * @param maskInactiveLanesOnCopy Whether Copy results must be masked
     *        using the active-lane mask in YMM2.
     *
     * For Copy operations:
     *   - Copies the left operand into the result.
     *   - When maskInactiveLanesOnCopy is true, applies the active-lane
     *     mask so inactive lanes contain zero.
     *
     * For arithmetic operations:
     *   - Loads the right operand from its temporary stack slot into YMM1.
     *   - Performs the requested operation using YMM0 and YMM1.
     *   - Stores the result in the register assigned to the result slot,
     *     or in the result slot's stack memory if no register is assigned.
     *
     * The result stays in its assigned register or is stored in its stack slot.
     *
     * Example:
     *   YMM0 (left):  [1.0, 2.0, 3.0, 4.0]
     *   YMM1 (right): [2.0, 3.0, 4.0, 5.0]
     *
     *   Add result:   [3.0, 5.0, 7.0, 9.0]
     */
    const auto emitSimdInstructions =
        [&](const std::vector<FloatingSimdInstruction> &instructions, bool maskInactiveLanesOnCopy)
    {
        for (const auto &instruction : instructions)
        {
            const auto left = emitLoadFourLaneOperand(leftOperand, instruction.left);

            if (instruction.operation == FloatingSimdOperation::Copy && !maskInactiveLanesOnCopy)
            {
                storeFourLanesInTempSimdSlot(instruction.resultSlot, left);
                continue;
            }

            // --------------------------------------------------------
            // A hot result writes straight into its assigned register.
            // --------------------------------------------------------
            const auto resultRegister = registerAssignedToSlot[instruction.resultSlot];
            const auto destination = resultRegister.value_or(leftOperand);

            if (instruction.operation == FloatingSimdOperation::Copy)
            {
                // ------------------------------------
                // Apply the active-lane mask in YMM2.
                // destination = left & YMM2
                // ------------------------------------
                vandpd(destination, left, activeLaneMask);
            }
            else
            {
                const auto right = emitLoadFourLaneOperand(rightOperand, instruction.right);

                switch (instruction.operation)
                {
                case FloatingSimdOperation::Copy:
                    break;

                case FloatingSimdOperation::Add:
                    // --------------------------
                    // destination = left + right
                    // --------------------------
                    vaddpd(destination, left, right);
                    break;
                case FloatingSimdOperation::Subtract:
                    vsubpd(destination, left, right);
                    break;
                case FloatingSimdOperation::Multiply:
                    vmulpd(destination, left, right);
                    break;
                case FloatingSimdOperation::Divide:
                    vdivpd(destination, left, right);
                    break;
                }
            }

            // --------------------------------------------------
            // If no YMM register is assigned to the result slot,
            // store the four values in the slot's stack memory.
            // --------------------------------------------------
            if (!resultRegister)
                storeFourLanesInTempSimdSlot(instruction.resultSlot, destination);
        }
    };

    // -------------------------------------------------------------------
    // Reserve stack space for the SIMD temporary slots.
    // Each slot holds one 256-bit vector (four doubles).
    //
    // This generated code makes no function calls, so RSP (stack pointer)
    // remains unchanged while the SIMD temporary slots are in use.
    // -------------------------------------------------------------------
    sub(stackPointer, tempStorageBytes);

    // ---------------------------------------------
    // Clear all four 64-bit lanes of YMM3 to zero.
    // YMM3 accumulates the number of iterations completed by each lane.
    //
    // YMM3 = YMM3 xor YMM3
    // (0 XOR 0 = 0; 1 XOR 1 = 0)
    // ---------------------------------------------
    vpxor(laneStepCounts, laneStepCounts, laneStepCounts);

    // -----------------------------------------------------------
    // The body stores the outer loop start and count. The plan stores
    // the inner loop start and count. Each lane starts at a different column.
    //
    // ECX  (32-bit): number of rows remaining (loop counter).
    // R10D (32-bit): current row index
    // EDX  (32-bit): number of columns remaining in the current row.
    // R11D (32-bit): first column index in the current batch.
    //      For example, if the columns (inner loop indexes) are numbered:
    //          0  1  2  3  4  5  6  7
    //
    //      The batches are:
    //         Batch 1: [0, 1, 2, 3]
    //         Batch 2: [4, 5, 6, 7]
    //
    //      R11D holds 0 for the first batch and 4 for the second.
    // -----------------------------------------------------------
    mov(remainingRows, body.iterationCount);
    mov(currentRowIndex, body.initialIndexValue);

    const auto outerLoopStart = newJumpLabel();
    const auto innerLoopStart = newJumpLabel();
    const auto recurrenceLoopStart = newJumpLabel();
    const auto nextBatchStart = newJumpLabel();

    // ---------------------------------------------------------
    // 1 (bind): Mark the beginning of the outer loop.
    // 2 (vmovd): Copy the current 32-bit int row index (R10D) into 128-bit XMM0.
    // 3 (vpbroadcastd): Copy that integer into all four 32-bit positions of XMM0. Ex: [5, 5, 5, 5]
    // 4 (vcvtdq2pd): Convert the four 32-bit integers into four 64-bit doubles. Ex: [5.0, 5.0, 5.0, 5.0]
    // 5 (vmovupd): Store the four equal row indices in the SIMD slot. Ex: [5.0, 5.0, 5.0, 5.0]
    // 6 and 7 (mov): Reset the remaining column count and first column index for this row.
    // ---------------------------------------------------------
    bind(outerLoopStart);
    vmovd(rowIndices32, currentRowIndex);
    vpbroadcastd(rowIndices32, rowIndices32);
    vcvtdq2pd(rowIndicesAsDoubles, rowIndices32);
    storeFourLanesInTempSimdSlot(body.outerIndexSlot, rowIndicesAsDoubles);
    mov(remainingColumns, plan.iterationCount);
    mov(firstLaneIndex, plan.firstLaneIndex);

    // -------------------------------------------------------------------------
    // 1 (bind): Mark the beginning of the innet loop.
    // 2 (vmovd): Copy the first column index into the lowest 32 bits of XMM0.
    // 3 (vpbroadcastd): Copy that index into all four 32-bit positions of XMM0.
    //                  Ex (in first batch): [0, 0, 0, 0]
    // 4 (vpaddd): Add the four column offsets to those indices.
    //             Ex: [0, 0, 0, 0] + [0, 1, 2, 3] = [0, 1, 2, 3]
    // 5 (vcvtdq2pd): Convert the four 32-bit column indices into four 64-bit doubles.
    //                Ex: [0.0, 1.0, 2.0, 3.0]
    // 6 save those indexes in memory or in registers assigned to innerIndexSlot (because the generated inner-loop instructions need to access them)
    // 7: emit inner loop
    // 8: emit ops before inner loop
    // -------------------------------------------------------------------------
    bind(innerLoopStart);
    vmovd(columnIndices32, firstLaneIndex);
    vpbroadcastd(columnIndices32, columnIndices32);
    vpaddd(columnIndices32, columnIndices32, vectorIndexOffsets);
    vcvtdq2pd(columnIndicesAsDoubles, columnIndices32);
    storeFourLanesInTempSimdSlot(body.innerIndexSlot, columnIndicesAsDoubles);
    emitSimdInstructions(body.innerLoop, false);
    emitSimdInstructions(body.opsBeforeInnerLoop, false);

    // -------------------------------------------------------------------------
    // 1 (vpcmpeqd): Initialize all four SIMD lanes as active.
    //
    //     Each lane is compared with itself, so every comparison succeeds.
    //     The resulting mask contains all bits set to 1 in every lane.
    //
    // 2: Calculate how many columns remain in the final partial batch.
    //
    //     Example (four lanes):
    //       10 columns = 2 full batches + 2 remaining columns.
    //       activeLanesInLastBatch = 10 % 4 = 2
    //
    // 11: Only prepare a special mask if the final batch is partial.
    //
    //     cmp: Check whether fewer than four columns remain.
    //     jae: Skip the special mask remaining colums >= 4 lanes.
    //
    // 12 (vmovupd): Load the mask for the final partial batch.
    //
    //     Example (two remaining columns):
    //       Lane:       [0, 1, 2, 3]
    //       Active:     [1, 1, 0, 0]
    //
    //     The unused lanes are disabled so they cannot contribute
    //     to the loop's results.
    // -------------------------------------------------------------------------
    vpcmpeqd(activeLaneMask, activeLaneMask, activeLaneMask);
    const auto activeLanesInLastBatch = plan.iterationCount % lanes;
    if (activeLanesInLastBatch != 0)
    {
        const auto maskReady = newJumpLabel();

        cmp(remainingColumns, lanes);
        jae(maskReady);

        // -------------------------------
        // save the lane indexes in memory
        // -------------------------------
        vmovupd(activeLaneMask, lastBatchMask);
        bind(maskReady);
    }

    // -------------------------------------------------------------------------
    // 1 (mov): Initialize the maximum number of recurrence steps for this batch.
    //          R8D holds the remaining number of steps.
    //
    // 2 (bind): Mark the beginning of the recurrence loop.
    //
    // 3: Emit the instructions that run before checking the return condition.
    //
    // 4 and 5: Load the left and right values for all four lanes into SIMD registers.
    //
    // 6 (vcmppd): Compare the values in each lane using the selected condition:
    //             - Greater: left value > right value.
    //             - Less:    left value < right value.
    //
    //             These are ordered comparisons. If either value is NaN,
    //             the comparison is false, just as in a scalar < or > comparison.
    //
    // 7 (vandnpd): Keep a lane active only if it was already active and its
    //              return condition is false.
    //
    //              Formula: activeLaneMask = ~exitMask & activeLaneMask
    //
    //              Once a lane becomes inactive, it stays inactive until
    //              the next batch.
    //
    // 8 (vmovmskpd): Extract one active/inactive bit from each of the four lanes
    //                and place the four bits in EAX.
    //
    // 9 (test): Check whether all four bits are zero.
    //
    // 10 (jz): If no lanes remain active, jump to the beginning of the next batch.
    // -------------------------------------------------------------------------
    mov(remainingRecurrenceSteps, body.maxIterations);
    bind(recurrenceLoopStart);
    emitSimdInstructions(body.opsBeforeIfThenReturn, false);
    const auto leftIfValue = emitLoadFourLaneOperand(leftOperand, body.leftIfValue);
    const auto rightIfValue = emitLoadFourLaneOperand(rightOperand, body.rightIfValue);
    const auto exitComparison =
        body.returnWhenLeftValueIsGreater ? OrderedComparison::Greater : OrderedComparison::Less;
    vcmppd(exitMask, leftIfValue, rightIfValue, exitComparison);
    vandnpd(activeLaneMask, exitMask, activeLaneMask);
    // EAX receives one bit per active lane. Zero means the batch is done.
    vmovmskpd(activeLaneBits, activeLaneMask);
    test(activeLaneBits, activeLaneBits);
    jz(nextBatchStart);

    // -------------------------------------------------------------------------
    // 11 (vpsubq): Increment the step count of each active lane.
    //
    //              Active lanes contain all bits set to 1, which represents -1
    //              as a signed 64-bit integer. Subtracting -1 adds one:
    //
    //                  5 - (-1) = 6
    //
    //              Inactive lanes contain all bits set to 0, so their step
    //              counts remain unchanged.
    //
    // 12: Emit the instructions that run after checking the return condition.
    //
    // 13 (sub): Decrease the remaining recurrence step count for this batch.
    //
    // 14 (jnz): If recurrence steps remain, jump back to the beginning
    //           of the recurrence loop.
    // -------------------------------------------------------------------------
    vpsubq(laneStepCounts, laneStepCounts, activeLaneMask);
    emitSimdInstructions(body.opsAfterIfThenReturn, true);
    sub(remainingRecurrenceSteps, 1);
    jnz(recurrenceLoopStart);

    // -------------------------------------------------------------------------
    // 15 (bind): Mark the point where execution continues after a batch finishes.
    //
    // 16 (add): Advance the first column index by four to start the next batch.
    //
    // 17 (sub): Decrease the number of columns remaining in the current row
    //           by four.
    //
    // 18 (ja): If columns remain, jump back to the beginning of the inner loop
    //          to process the next batch.
    //
    // 19 (add): All columns in the current row have been processed.
    //           Advance to the next row.
    //
    // 20 (sub): Decrease the number of rows remaining.
    //
    // 21 (jnz): If rows remain, jump back to the beginning of the outer loop.
    // -------------------------------------------------------------------------
    bind(nextBatchStart);
    add(firstLaneIndex, lanes);
    sub(remainingColumns, lanes);
    ja(innerLoopStart);
    add(currentRowIndex, 1);
    sub(remainingRows, 1);
    jnz(outerLoopStart);

    // -------------------------------------------------------------------------
    // 22: Only the lowest 32 bits of the final result are used.
    //     This preserves the wrapping behavior of 32-bit integer addition.
    //
    // 23 (vextracti128): Extract the upper 128 bits of laneStepCounts
    //                    (selector 1), containing the step counts of lanes 2 and 3.
    //
    // 24 (vpaddq): Add the two extracted 64-bit counts to the corresponding
    //              counts from lanes 0 and 1.
    //
    //              Before: [ lane 2, lane 3 ]
    //              Add:    [ lane 0, lane 1 ]
    //              Result: [ lane 0 + lane 2, lane 1 + lane 3 ]
    //
    // 25 (vpsrldq): Shift the two 64-bit sums right by 8 bytes (one 64-bit value).
    //               This moves the first sum into the upper 64 bits and
    //               fills the lower 64 bits with zeros.
    //
    // 26 (vpaddq): Add the two sums together. The total is now in the
    //              lowest 64 bits of partialStepCounts.
    //
    // 27 (vmovd): Copy the lowest 32 bits of the total into scalarResult.
    //
    // 28 (add): Add the initial accumulator value to the step count.
    //           The 32-bit addition preserves wrapping integer behavior.
    //
    // 29 (add): Restore the stack pointer by releasing the temporary storage
    //           reserved for this SIMD batch.
    //
    // 30 (vzeroupper): Clear the upper 128 bits of all YMM registers before
    //                  returning to code that may use legacy SSE instructions.
    //
    // 31 (jmp): Jump to the end of the generated SIMD loop.
    // -------------------------------------------------------------------------
    vextracti128(partialStepCounts, laneStepCounts);
    vpaddq(partialStepCounts, partialStepCounts, lowerLaneStepCounts);
    vpsrldq(shiftedStepCount, partialStepCounts, sizeof(std::uint64_t));
    vpaddq(partialStepCounts, partialStepCounts, shiftedStepCount);
    vmovd(scalarResult, partialStepCounts);
    add(scalarResult, body.initialAccumulatorValue);
    add(stackPointer, tempStorageBytes);
    vzeroupper();
    jmp(simdLoopEnd);

    // -------------------------------------------------------------------------
    // 32: Define the column offset for each of the four SIMD lanes.
    //
    //     Lane:       [0, 1, 2, 3]
    //     Offset:     [0, 1, 2, 3]
    //
    //     These offsets are added to the first column index of each batch
    //     to calculate the column index processed by each lane.
    //
    // 33 (bind): Mark the position where the four column offsets will be embedded.
    //
    // 34 (embed): Copy the four 32-bit column offsets into the generated
    //              machine-code buffer as data, not as instructions.
    //
    // 35: Only create a mask if the final batch has fewer than four active lanes.
    //
    // 36: Initialize all four 64-bit mask values to zero.
    //
    // 37: Set all bits to 1 for each active lane.
    //
    //     Example (two active lanes):
    //       Lane:   [0, 1, 2, 3]
    //       Mask:   [active, active, inactive, inactive]
    //
    //     An active lane contains UINT64_MAX (all 64 bits set to 1).
    //     An inactive lane contains 0 (all 64 bits set to 0).
    //
    // 38 (bind): Mark the position where the final batch mask will be embedded.
    //
    // 39 (embed): Copy the four 64-bit mask values into the generated
    //              machine-code buffer as data, not as instructions.
    // -------------------------------------------------------------------------
    const std::array<std::int32_t, lanes> laneOffsets{0, 1, 2, 3};
    bind(vectorIndexOffsets);
    embed(laneOffsets.data(), sizeof(laneOffsets));
    if (activeLanesInLastBatch != 0)
    {
        std::array<std::uint64_t, lanes> mask{};

        // ----------------------------------
        // Mark each active lane.
        // UINT64_MAX = all 64 bits set to 1.
        // ----------------------------------
        for (unsigned lane = 0; lane < activeLanesInLastBatch; ++lane)
            mask[lane] = UINT64_MAX;

        bind(lastBatchMask);
        embed(mask.data(), sizeof(mask));
    }

    // -------------------------------------------------------------------------
    // Embed the distinct double-precision constants collected while generating
    // the SIMD instructions. Each constant is stored using its exact 64-bit
    // representation so vbroadcastsd can load it into all four SIMD lanes.
    // -------------------------------------------------------------------------
    for (const auto &constant : constantValues)
    {
        // ------------------------------------------------------------
        // Binds the label to the current code offset.
        //      Mark the position where this constant's bits will be stored.
        // Copy the constant's bits into the buffer as data, not as instructions.
        // ------------------------------------------------------------
        bind(constant.label);
        embed(&constant.bits, sizeof(constant.bits));
    }

    bind(simdLoopEnd);

    return storeSimdResultVariable();
}

} // namespace jit
