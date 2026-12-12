#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "floating_simd.hpp"

namespace jit
{

/**
 * @brief Describes how the JIT executes a loop such as:
 *
 *     for (i = 0; i < x; i++)
 *         result = result + i;
 *
 * The method may return early when its exit condition is met.
 * Otherwise, it runs up to `maxIterations`.
 *
 * The returned values are added to an integer result.
 *
 * The plan contains the instructions and loop information needed
 * to perform these calculations using SIMD.
 *
 * Loop example:
 *  total = 0
 *  repeat while condition:
 *      if second_condition:
 *           break
 *      amen
 *      total = total + x * y
 *  amen
 */
struct SimdLoopBodyPlan
{
    /**
     * @brief Instructions in the inner-loop
     */
    std::vector<FloatingSimdInstruction> innerLoop;

    /**
     * @brief Instructions that initialize the variables used in the loop.
     */
    std::vector<FloatingSimdInstruction> opsBeforeInnerLoop;

    /**
     * @brief Calculations before 'if x > y: return i'
     */
    std::vector<FloatingSimdInstruction> opsBeforeIfThenReturn;

    /**
     * @brief Calculations after 'if x > y: return i'
     */
    std::vector<FloatingSimdInstruction> opsAfterIfThenReturn;

    /**
     * @brief 'if leftIfValue > rightIfValue: return z'
     */
    FloatingSimdOperand leftIfValue, rightIfValue;

    /**
     * @brief Whether the method returns when the left > right.
     *
     * When false, it returns when the left < right.
     */
    bool returnWhenLeftValueIsGreater = true;

    /**
     * The outer loop selects which group of values is being processed.
     * The inner loop selects an individual value within the current group.
     * Temporary slots hold intermediate calculation results.
     */
    unsigned outerIndexSlot, innerIndexSlot, tempSlotCount;

    static constexpr unsigned avx2Lanes = 4;
    /**
     * @brief Physical YMM registers assigned to temporary slots.
     *
     * Slots without an assigned register keep their values in stack memory.
     *
     * Assigning registers to frequently used slots avoids repeatedly loading
     * values from and storing values to memory, improving execution speed.
     */
    std::vector<std::optional<unsigned>> registersAssignedToSlots;

    std::int32_t initialIndexValue;
    std::uint32_t iterationCount, maxIterations;

    /**
     * @brief Initial value of the accumulator before the repeated calculation.
     *
     * The accumulator stores the running result.
     * Each iteration adds its calculated value to the accumulator.
     *
     * Example:
     *     total = 0
     *     total = total + 10
     *     total = total + 20
     *
     * The initial accumulator value is 0, and the final result is 30.
     */
    std::uint32_t initialAccumulatorValue;
};

} // namespace jit
