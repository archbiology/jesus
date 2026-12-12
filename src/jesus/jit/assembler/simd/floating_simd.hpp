#pragma once

#include <string>

namespace jit
{

/**
 * @brief An input to a floating-point SIMD operation.
 */
struct FloatingSimdOperand
{
    unsigned slot = 0;

    double constant = 0;
    bool isConstant = false;
    bool isDouble = false;

    /**
     * @brief Source name for this use of the operand
     *
     * For diagnostics, when --print-ir
     */
    std::string sourceVarname;
};

enum class FloatingSimdOperation
{
    Copy,
    Add,
    Subtract,
    Multiply,
    Divide
};

/**
 * @brief Describes one floating-point SIMD operation.
 *
 * Example: result = left + right
 */
struct FloatingSimdInstruction
{
    FloatingSimdOperand left;
    FloatingSimdOperand right;
    FloatingSimdOperation operation;

    unsigned int resultSlot;

    /**
     * @brief Variable written by this instruction, when it has one
     *
     * For diagnostics, when --print-ir
     */
    std::string destinationVarname;

    /**
     * @brief Copies a value into a SIMD storage slot.
     *
     * Example: destination = source
     */
    static FloatingSimdInstruction Copy(unsigned int destinationSlot, FloatingSimdOperand source)
    {
        return {source, {}, FloatingSimdOperation::Copy, destinationSlot};
    }

    /**
     * @brief Adds two values and stores the result in a SIMD slot.
     *
     * Example: destination = left + right
     */
    static FloatingSimdInstruction Add(FloatingSimdOperand left, FloatingSimdOperand right, unsigned destination)
    {
        return {left, right, FloatingSimdOperation::Add, destination};
    }
};

} // namespace jit
