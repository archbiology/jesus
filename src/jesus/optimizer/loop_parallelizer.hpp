#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <memory>
#include <vector>

#include "jit/assembler/simd/floating_loop_sum.hpp"

class Stmt;

class LoopParallelizer
{
public:
    void run(std::vector<std::unique_ptr<Stmt>> &program) const;
};

/**
 * @brief Describes a loop that the JIT may execute using SIMD/AVX2.
 *
 * The regular bytecode loop remains available for execution
 * when the SIMD implementation cannot be used (when using VM).
 */
struct SimdLoopPlan
{
    std::size_t loopStartOffset = 0;
    /**
     * @brief Where execution continues after the loop.
     */
    std::size_t resumeOffset = 0;

    /**
     * @brief where the method stores the variable that receives the sum.
     */
    std::string resultVariableName;
    std::uint32_t resultVariableSlot = 0;

    /**
     * @brief The initial value of the loop index.
     *
     * In 'for i = 4; i < 14; i++', indexInitialValue is 4
     */
    std::int32_t indexInitialValue;

    /**
     * @brief The number of times the loop body executes.
     *
     * In 'for i = 4; i < 14; i++', iterationCount is 10
     */
    std::uint32_t iterationCount;

    jit::SimdLoopBody simdLoopBody;

    std::string describe() const;
};
