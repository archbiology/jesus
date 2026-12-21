#include "assembler.hpp"
#include "optimizer/loop_parallelizer.hpp"
#include "optimizer/loop_parallelizer/integer_sum_plan.hpp"
#include "optimizer/loop_parallelizer/double_sum_plan.hpp"

#include <cstring>
#include <iostream>
#include <vector>

#include "spirit/value.hpp"
#include "vm/opcode.hpp"

namespace jit
{

void Assembler::releaseCompilationData()
{
    jitCompilationStack.clear();
    jitCompilationStack.shrink_to_fit();
    globalVariableTypes.clear();
    globalVariableTypes.shrink_to_fit();
    localVariableTypes.clear();
    localVariableTypes.shrink_to_fit();
    localsToReadFromStack.clear();
    localsToReadFromStack.shrink_to_fit();
    globalsToReadFromStack.clear();
    globalsToReadFromStack.shrink_to_fit();
    ir = nullptr;
    chunksMap = nullptr;
}

/**
 * @brief Compiles validated IR instructions into assembly.
 */
bool Assembler::compileToMachineCode(const IR &input)
{
    jitCompilationStack.clear();
    globalVariableTypes.clear();
    localVariableTypes.clear();
    ir = &input;
    nextInternalJumpLabel = static_cast<std::uint32_t>(input.instructions.size() + 1);

    bool skipNextInstruction = false;
    const auto &simdLoopPlan = input.simdLoopPlan;
    const auto &integerSumPlan = input.integerSumPlan;
    const auto &doubleSumPlan = input.doubleSumPlan;

    for (std::size_t index = 0; index < ir->instructions.size(); ++index)
    {
        markJumpTarget(static_cast<std::uint32_t>(index));

        if (skipNextInstruction)
        {
            skipNextInstruction = false;
            continue;
        }

        // ----------------------------------------------------------------
        // Replace the planned loop with SIMD instructions when the current
        // assembler supports it.
        //
        // The scalar initializer has already executed. Only the loop is
        // replaced. If SIMD is unavailable, the regular bytecode is used.
        // ----------------------------------------------------------------
        const bool isPlannedSimdLoop = simdLoopPlan && index == simdLoopPlan->loopStartOffset;
        const bool canReplaceLoop =
            isPlannedSimdLoop && jitCompilationStack.empty() && simdLoopPlan->resultVariableSlot < input.localCount;

        if (canReplaceLoop && emitSimdLoopSum(*simdLoopPlan))
        {
            index = simdLoopPlan->resumeOffset - 1;
            continue;
        }

        // ---------------------------------------
        // Convert IntegerSumPlan to machine code
        // ---------------------------------------
        const bool isIntegerSumLoopStart = integerSumPlan && index == integerSumPlan->loopDetails.loopStartOffset;
        const bool canReplaceIntLoop = isIntegerSumLoopStart && jitCompilationStack.empty();
        if (canReplaceIntLoop && emitIntegerSum(*integerSumPlan))
        {
            index = integerSumPlan->loopDetails.resumeOffset - 1;
            continue;
        }

        // --------------------------------------------------------------
        // Convert DoubleSumPlan to machine code if SIMD is NOT disabled
        // --------------------------------------------------------------
        const bool isDoubleSumLoopStart = doubleSumPlan && index == doubleSumPlan->loopDetails.loopStartOffset;
        const bool canReplaceDoubleLoop = isDoubleSumLoopStart && jitCompilationStack.empty();
        if (canReplaceDoubleLoop && emitDoubleSum(*doubleSumPlan))
        {
            index = doubleSumPlan->loopDetails.resumeOffset - 1;
            continue;
        }

        const Instruction &instruction = ir->instructions[index];
        const OpCode opcode = instruction.opcode;

        if (opcode == OpCode::PUSH_LITERAL)
        {
            if (!emitPushLiteral(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::CREATE_GLOBAL || opcode == OpCode::WRITE_GLOBAL)
        {
            if (!emitStoreGlobal(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::READ_GLOBAL)
        {
            if (!emitReadGlobal(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::WRITE_LOCAL)
        {
            if (!emitStoreLocal(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::READ_LOCAL)
        {
            if (!emitReadLocal(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::CREATE_INSTANCE)
        {
            if (!emitCreateInstance())
                return false;

            continue;
        }

        if (opcode == OpCode::CALL)
        {
            if (!emitCall(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::JUMP)
        {
            if (!emitJump(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::JUMP_IF_FALSE)
        {
            if (!emitJumpIfFalse(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::INIT_REPEAT_COUNT)
        {
            if (!emitRepeatNTimes(instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::ADD_LOCAL_LITERAL_STORE || opcode == OpCode::ADD_LOCAL_LITERAL_STORE_JUMP)
        {
            // We normally have this in 'repeat while', 'repeat N times'
            // destination = source + literal (i = i + 1)
            if (!emitAddLiteralToLocal(instruction))
                return false;

            // The fused VM opcode leaves its JUMP in the IR. Emit it on the next pass.
            continue;
        }

        if (isFusedLocalOperation(opcode))
        {
            if (!emitExecuteFusedLocalOperation(index))
                return false;

            skipNextInstruction = opcode == OpCode::JUMP_IF_NOT_ADD_LOCAL_LOCAL_GREATER_LITERAL;
            continue;
        }

        if (isComparisonBranch(opcode))
        {
            // -------------------------------------
            // [index]     JUMP_IF_*
            // [index + 1] TARGET 50
            // [index + 2] NEXT_INSTRUCTION
            // -------------------------------------
            if (index + 1 >= ir->instructions.size())
                return false;

            const std::uint32_t jumpTarget = ir->instructions[index + 1].operand;
            if (!emitComparisonBranch(instruction, jumpTarget))
                return false;

            // ----------------------------------------------------
            // This example code:
            //
            //     create age = 15
            //
            //     if age < 18:
            //       say "You are a minor"
            //     else:
            //       say "You are an adult"
            //
            //     say "Have a nice day"
            //
            // Is conceptually like this:
            //       compare age, 18
            //
            //       jump_if_not_less  <-- We are at this point.
            //       label_5           <-- label_5 is NOT an instruction but the operand of 'jump_if_not_less label_5'
            //                             meaning (jump to label_5 if not less than 18) that is why we have skipNextInstruction
            //
            //       say "You are a minor"
            //       jump label_7
            //
            //   label_5:
            //      say "You are an adult"
            //
            //   label_7:
            //      say "Have a nice day"
            //
            // "If age is NOT less than 18, jump to instruction 5."
            // ----------------------------------------------------
            skipNextInstruction = true;
            continue;
        }

        if (isComparison(opcode))
        {
            if (!emitComparison(opcode))
                return false;

            continue;
        }

        if (isArithmetic(opcode))
        {
            if (!emitBinaryArithmeticOperation(opcode))
                return false;

            continue;
        }

        OpCode operation{};
        if (isFusedOpForRightLiteral(opcode, operation))
        {
            if (!emitFusedLiteralRight(operation, instruction))
                return false;

            continue;
        }

        if (opcode == OpCode::PRINT)
        {
            if (!emitPrint())
                return false;

            continue;
        }

        if (opcode == OpCode::WAIT)
        {
            if (!emitWait())
                return false;

            continue;
        }

        if (opcode == OpCode::EXIT)
        {
            // EXIT inside methods is not supported by the JIT yet.
            if (ir->localCount != 0)
                return false;

            break;
        }

        if (opcode == OpCode::RETURN)
        {
            if (ir->localCount == 0 || !emitReturn())
                return false;

            // A conditional (if) may lead to this RETURN while other instructions
            // still remain in the method. Skip them because the method has returned.

            // A conditional return must skip the remaining instructions in the method.
            //
            // Example:
            //   label_49:
            //       if condition:
            //           return
            //           jump label_50  // Skip the remaining instructions.
            //
            //       say "still running"
            //   label_50:              // End of the method.
            //
            // TODO: allow 'return' only inside methods to avoid this 'unnecessary' jump
            // -------------------------------------------------------------------------
            jump(static_cast<std::uint32_t>(ir->instructions.size()));
            continue;
        }

        return false;
    }

    // --------------------------------------------------------
    // Mark the end of the program/method as a jump destination
    // --------------------------------------------------------
    markJumpTarget(static_cast<std::uint32_t>(ir->instructions.size()));
    return true;
}

} // namespace jit
