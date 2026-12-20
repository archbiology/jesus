#pragma once

#include <optional>

#include "integer_sum_plan.hpp"
#include "jit/assembler/simd/floating_simd.hpp"

struct DoubleSumPlan
{
    static constexpr unsigned laneCount = 4;

    SumLoopDetails loopDetails;
    double initialAccumulatorValue;
    std::vector<jit::FloatingSimdInstruction> operations;
    jit::FloatingSimdOperand valueToAdd;

    // Slot zero holds the loop index for each lane.
    unsigned tempSlotCount = 1;

    /**
     * @brief Formats the plan for --print-ir.
     */
    std::string describe() const;

    using ConvertToFloatingSimdOperand = std::optional<jit::FloatingSimdOperand>(
        const Expr *expr,
        const std::unordered_map<std::string, jit::FloatingSimdOperand> &variables,
        std::vector<jit::FloatingSimdInstruction> &operations,
        unsigned int &tempSlotCount,
        bool allowDivision);

    /**
     * @brief Builds the plan after the optimizer has checked that each iteration can calculate its value independently.
     */
    static std::shared_ptr<const DoubleSumPlan> makeDoubleSumPlan(
        SumLoopDetails loopDetails,
        const std::unordered_map<std::string, Value> &initialVars,
        std::span<const std::unique_ptr<Stmt>> tempDeclarations,
        const Expr &expressionToAdd,
        ConvertToFloatingSimdOperand &toFloatingSumOperand);
};
