#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

class Expr;
class Stmt;
class Value;

enum class CountedSumScope
{
    MethodLocals,
    ProgramGlobals
};

// Shared by integer and double sum plans. The compiler fills the slot and
// offset fields while leaving the scalar loop in [loopStartOffset, resumeOffset).
struct SumLoopDetails
{
    CountedSumScope scope;
    std::string indexName;
    std::string accumulatorName;
    std::int32_t initialIndex;
    std::uint32_t iterationCount;
    std::uint32_t indexSlot = 0;
    std::uint32_t accumulatorSlot = 0;
    std::size_t loopStartOffset = 0;
    std::size_t resumeOffset = 0;
};

// AVX2/SIMD YMM registers printed with --print-ir
struct SumLoopRegisters
{
    static constexpr unsigned index = 0;
    static constexpr unsigned indexStep = 1;
    static constexpr unsigned total = 2;
    static constexpr unsigned leftConstant = 3;
    static constexpr unsigned rightConstant = 4;
    static constexpr unsigned firstTemporary = 5;
    static constexpr unsigned temporaryCount = 16 - firstTemporary;
};

struct IntegerSumOperand
{
    enum class Kind
    {
        Index,
        Literal,
        Temporary
    };

    Kind kind;

    // Literal bits for ints, or slot number.
    std::uint32_t value = 0;
    std::string sourceVarname;
};

struct IntegerSumOperation
{
    enum class Operator
    {
        Add,
        Subtract,
        Multiply
    };

    Operator op;
    IntegerSumOperand left;
    IntegerSumOperand right;
    std::string destinationVarname;
};

struct IntegerSumPlan
{
    static constexpr unsigned laneCount = 8;

    SumLoopDetails loopDetails;
    std::int32_t initialAcccumulatorValue;

    std::vector<IntegerSumOperation> operations;

    // Operand holding the value for this iteration, for example the result of i * i.
    IntegerSumOperand valueToAdd;

    std::string describe() const;
};

std::shared_ptr<const IntegerSumPlan> makeIntegerSumPlan(
    SumLoopDetails loopDetails,
    const std::unordered_map<std::string, Value> &initialVariables,
    std::span<const std::unique_ptr<Stmt>> temporaryDeclarations,
    const Expr &expressionToAdd);
