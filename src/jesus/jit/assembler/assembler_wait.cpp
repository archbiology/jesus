#include "assembler.hpp"

#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>

namespace jit
{

/**
 * @brief Runtime helper called by JIT-generated code for `wait`.
 *
 * The duration arrives in milliseconds in XMM0 (System V AMD64 ABI).
 * Non-positive (and non-finite) durations are not errors:
 *    print the same warning as the interpreter and return immediately,
 *    so code can safely do `wait time seconds` even when `time` is zero or negative.
 */
extern "C" void JesusJitWait(double milliseconds)
{
    if (!std::isfinite(milliseconds) || milliseconds <= 0.0)
    {
        std::cerr << "[Warning] Skipping negative or zero wait\n";
        return;
    }

    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(milliseconds));
}

bool Assembler::emitWait()
{
    if (jitCompilationStack.empty())
        return false;

    // -------------------------------------------------------------
    // WAIT consumes the duration currently on top of the JIT stack.
    // -------------------------------------------------------------
    const Slot duration = jitCompilationStack.back();
    jitCompilationStack.pop_back();

    if (!duration.isNumeric())
        return false;

    const MemoryOffset offset = static_cast<MemoryOffset>(jitCompilationStack.size() * JIT_SLOT_SIZE_BYTES);

    // -------------------------------------------------------------------
    // The runtime helper takes a double, so both int and double slots are
    // loaded into XMM0 (the first floating-point argument register).
    // -------------------------------------------------------------------
    if (duration.isInt())
        cvtsi2sd(XMM0, dword_ptr(RSP, offset));
    else
        movsd(XMM0, qword_ptr(RSP, offset));

    mov(RAX, Immediate(&JesusJitWait));
    call(RAX);

    return true;
}

} // namespace jit
