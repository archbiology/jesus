#pragma once

namespace jit
{

/**
 * @brief 64-bit general-purpose registers (R = 64 bits)
 *
 * Architectural register numbering defined by the x86-64 instruction set:
 *
 *  Register: [0,     1,   2,   3,   4,   5,   6,   7,  8,    9,   10,   11,   12,   13,   14,   15]
 *    64-bit: [RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI,  R8,  R9,  R10,  R11,  R12,  R13,  R14,  R15]
 *    32-bit: [EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI, R8D, R9D, R10D, R11D, R12D, R13D, R14D, R15D]
 */
enum class Register
{
    /**
     * @brief RAX = Accumulator: Traditionally used for arithmetic, return values,
     * and certain instructions that implicitly operate on RAX.
     * A function returning a 64-bit integer normally places its result in RAX.
     *
     * System V: RAX/EAX contains the return values of functions.
     */
    RAX, // Accumulator
    EAX, // 32-bit lower bit of RAX

    /**
     * @brief RBX = Base: Historically used to hold the
     * base address of a data structure or memory region.
     *
     * Use it to hold a value that must survive across a function call.
     */
    RBX, // Base

    /**
     * @brief RCX = Counter: Traditionally used as a loop counter
     * and by instructions that repeat an operation.
     *
     * Use it to hold a temporary value or loop counter.
     */
    RCX, // Counter
    ECX, // 32-bit lower bit of RCX

    /**
     * @brief RDX = Data: Historically paired with RAX in some arithmetic operations,
     * such as multiplication and division.
     *
     * Use it to hold another operand, a function argument,
     * or part of a multiplication/division result.
     *
     * System V: RDX/EDX contains the third argument of a function.
     */
    RDX, // Data
    EDX, // 32-bit lower part of RDX

    /**
     * @brief RSI = Source index: Traditionally points to the source data when copying
     * or processing sequences of bytes, such as strings or arrays.
     *
     * System V: RSI contains the second argument of a function.
     *
     * Use it to hold a pointer to source data or a function argument.
     */
    RSI, // Source index

    /**
     * @brief RDI = Destination index: Traditionally points to the destination when
     * copying or processing sequences of bytes, such as strings or arrays.
     *
     * System V: RDI/EDI contains the first argument of a function.
     *
     * Use it to hold a pointer to destination data or a function argument.
     * RDI: 64-bit register
     * RDI (64 bits)
        ┌────────────────────────────────┐
        │            RDI                 │
        └────────────────────────────────┘
                      ┌──────────────────┐
                      │       EDI        │
                      └──────────────────┘
                      Lower 32 bits of RDI
     */
    RDI, // Destination index
    EDI, // The lower 32-bit of RDI. The first int arg of functions goes here, determined by System V.

    /**
     * @brief RBP = Base/frame pointer: Can hold the address of a function's stack frame,
     * making it easier to access local variables and function arguments
     * at known offsets.
     *
     * Use it to access stack-frame variables when using a frame pointer.
     */
    RBP, // Base/frame pointer

    /**
     * @brief RSP = Stack pointer: Holds the address of the top of the current stack.
     * PUSH and POP, function calls, returns, and local-variable storage
     * interact with the stack. Adjusting RSP changes the stack position,
     * so it must be managed carefully to preserve stack integrity and
     * the required alignment when calling functions.
     *
     * Use it to manage the stack and allocate space for temporary values or local variables.
     */
    RSP, // Stack pointer

    // -----------------------------------------------------------------------------
    // (64-bit) System V: fifth (R8) and sixth (R9) integer or pointer arguments.
    //
    // In x86-64, registers R8 through R15 are additional general-purpose registers.
    //
    // Each has a 64-bit version and a 32-bit version:
    //
    //   | 64-bit | 32-bit |
    //   |--------|--------|
    //   | R8     | R8D    |
    //   | R9     | R9D    |
    //   | R10    | R10D   |
    //   | R11    | R11D   |
    //   | R12    | R12D   |
    //   | R13    | R13D   |
    //   | R14    | R14D   |
    //   | R15    | R15D   |
    //
    // The D suffix means doubleword, which is 32 bits.
    // -----------------------------------------------------------------------------
    R8,
    R8D,

    R9,
    R9D,

    /**
     * @brief We use it to keep the 'current row index' in the SIMD outer loop
     */
    R10,
    R10D,

    R11,
    /**
     * @brief We use R11D to hold the first column index of the current batch of four columns.
     *
     * For example, if the columns (inner loop indexes) are numbered:
     *      0  1  2  3  4  5  6  7
     *
     * The batches are:
     *      Batch 1: [0, 1, 2, 3]
     *      Batch 2: [4, 5, 6, 7]
     *
     * R11D holds 0 for the first batch and 4 for the second.
     */
    R11D,

    R12,
    R12D,

    R13,
    R13D,

    R14,
    R14D,

    R15,
    R15D
};

/**
 * @brief SIMD registers used for floating-point and vector operations.
 *
 * XMM registers: 128 bits (16 bytes).
 * YMM registers: 256 bits (32 bytes).
 *
 * Each XMM register is the lower 128 bits of its corresponding YMM register.
 *
 * Architectural register numbering defined by the x86-64 instruction set:
 *
 *  Register: [   0,    1,    2,    3,    4,    5,    6,    7,    8,   9,     10,   11,     12,    13,    14,    15]
 *  XMM:      [XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15]
 *  YMM:      [YMM0, YMM1, YMM2, YMM3, YMM4, YMM5, YMM6, YMM7, YMM8, YMM9, YMM10, YMM11, YMM12, YMM13, YMM14, YMM15]
 *
 * In AVX/AVX2:
 *  - XMM = 128 bits (16 bytes).
 *  - YMM = 256 bits (32 bytes).
 *  - The lower 128 bits of YMM0 are XMM0.
 *  - The upper 128 bits of YMM0 have no separate XMM register name.
 *
 * System V calling convention applies to XMM registers as well as their corresponding YMM registers.
 * For example:
 *  - XMM0/YMM0: first floating-point argument and floating-point return value.
 *  - XMM1/YMM1: second floating-point argument.
 *  - XMM2–XMM7: subsequent floating-point arguments.
 *  - XMM8–XMM15: not used for the standard floating-point argument positions.
 */
enum class SimdRegister
{
    /**
     * @brief System V: XMM0 contains the first floating-point argument of a function.
     *
     * System V: XMM0 contains the floating-point return values of functions.
     */
    XMM0,
    YMM0,

    /**
     * @brief System V: XMM1 contains the second floating-point argument of a function.
     */
    XMM1,
    YMM1,

    XMM2,
    YMM2,

    XMM3,
    YMM3,

    XMM4,
    YMM4,

    XMM5,
    YMM5,

    XMM6,
    YMM6,

    XMM7,
    YMM7,

    XMM8,
    YMM8,

    XMM9,
    YMM9,

    XMM10,
    YMM10,

    XMM11,
    YMM11,

    XMM12,
    YMM12,

    /**
     * @brief YMM13 accumulates the number of iterations completed by each lane.
     */
    XMM13,
    YMM13,

    XMM14,
    YMM14,

    XMM15,
    YMM15
};

using enum Register;
using enum SimdRegister;

} // namespace jit
