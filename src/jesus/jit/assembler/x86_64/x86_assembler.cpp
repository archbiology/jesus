#include "x86_assembler.hpp"

#include <cstdint>
#include <stdexcept>

#include <asmjit/x86.h>

namespace jit
{

std::unique_ptr<ExecutableCode> X86Assembler::assemble(const IR &ir)
{
    std::size_t maxSlots = 0;
    if (!validateSupportedJitOperations(ir, maxSlots))
        return nullptr;

    // ----------------------------------------------------------
    // Destroy the previous code holder before creating a new one.
    // Labels belong to the previous CodeHolder, so drop them too.
    // ----------------------------------------------------------
    jumpLabels.clear();
    assembler.reset();
    code.reset();

    auto runtime = std::make_shared<asmjit::JitRuntime>();

    code = std::make_unique<asmjit::CodeHolder>();
    if (code->init(runtime->environment()) != asmjit::Error::kOk)
        return nullptr;

    assembler = std::make_unique<asmjit::x86::Assembler>(code.get());

    // --------------------------------------------------------------------
    // Reserve C++ stack memory for the JIT's temporary values plus two
    // extra slots: the JitContext pointer passed in RDI and the frame's
    // locals base passed in RSI.
    // Each JIT-compiler stack slot occupies 8 bytes (64 bits).
    // Example:
    //    RSP
    //     |
    //     +---------------------------+
    //     | Value slot 0 (8 bytes)    | Offset 0
    //     +---------------------------+
    //     | Value slot 1 (8 bytes)    | Offset 8
    //     +---------------------------+
    //     | Value slot 2 (8 bytes)    | Offset 16
    //     +---------------------------+
    //     | Value slot 3 (8 bytes)    | Offset 24
    //     +---------------------------+
    //     | JitContext* (8 bytes)     | Offset 32  <-- jitContextOffset
    //     +---------------------------+
    //     | locals base (8 bytes)     | Offset 40  <-- jitMethodsOffset
    //     +---------------------------+
    // --------------------------------------------------------------------
    jitContextOffset = static_cast<MemoryOffset>(maxSlots * JIT_SLOT_SIZE_BYTES);
    jitMethodsOffset = jitContextOffset + static_cast<MemoryOffset>(JIT_SLOT_SIZE_BYTES);
    const std::size_t usedBytes = (maxSlots + 2) * JIT_SLOT_SIZE_BYTES;

    // ---------------------------------------------------------------
    // Before calling our function, the CPU put its 8-byte (64 bits)
    // return address to the top of the stack
    // Imagine this function:
    //      void functionA() {
    //        functionB();
    //        say("I'm back in function A!");
    //      }
    //
    // Imagine the instructions in memory:
    //
    //      Memory address     Instruction
    //      ----------------------------------------
    //      1000               Call functionB
    //      1005               Say "I'm back in function A!"
    //      1010               ...
    //                         ...
    //      2000               void functionB () {
    //      2005                 Do something
    //      2010               Return }
    //
    // When the CPU executes call functionB at address 1000, it pushes 1005 onto the stack.
    // Why 1005?
    //    Because that's where execution must continue after functionB() finishes.
    //    The CPU then jumps to address 2000.
    //    When functionB() executes ret, the CPU retrieves 1005 from the stack
    //    and continues execution there.
    // ---------------------------------------------------------------
    constexpr std::size_t X86_64_RETURN_ADDRESS_SIZE_BYTES = 8;
    const std::size_t frameSize = ((usedBytes + 15) / 16) * 16 + X86_64_RETURN_ADDRESS_SIZE_BYTES;

    // -----------------------------------------------------------------------
    // Step 1: Reserve space for the JIT runtime values.
    //
    // At runtime, move the stack pointer to the beginning of the memory area
    // reserved for the JIT runtime (the JIT runtime stack), because when
    // the JIT runtime is called, RSP is "at the end of the stack".
    //
    // The x86-64 stack grows toward LOWER memory addresses.
    //
    // Imagine a stack with 90 bytes, numbered from 0 to 89:
    //
    // Higher addresses
    //       89  <-- RSP starts here
    //       88
    //       87
    //       ...
    //        2
    //        1
    //        0
    // Lower addresses
    //
    // If a function needs 2 bytes, RSP moves from address 89 to address 87.
    // It does NOT move from address 0 to address 2.
    //
    // This is a convention adopted by the x86 architecture. The stack grows
    // downward, so we use SUB to reserve space and ADD to release it.
    //
    // Before SUB:
    //       89  <-- RSP
    //       88
    //       87
    //
    // After SUB RSP, 2:
    //       89
    //       88
    //       87  <-- RSP
    //
    // This subtraction is not executed while compiling the JIT code.
    // It becomes an assembly instruction that executes when the generated
    // assembly function is called with code->execute() by the JitEngine.
    // -----------------------------------------------------------------------
    sub(RSP, Immediate(static_cast<std::int64_t>(frameSize)));

    // --------------------------------------------------------
    // Store the address contained in RDI at the memory
    // location identified by RSP + jitContextOffset.
    //
    // System V: RDI contains the first function argument.
    // When the following code is called by the JitEngine:
    //
    //      JitContext context;
    //      code->execute(context);
    //
    // RDI contains the address of JitContext*.
    //
    // We save the JitContext address received in RDI
    // into the JIT runtime stack for later use, because
    // other function calls may change RDI.
    // ---------------------------------------------------
    mov(qword_ptr(RSP, jitContextOffset), RDI);

    // ----------------------------------------
    // Save the jitMethodsOffset received in RSI
    // into the JIT runtime stack.
    // ----------------------------------------
    mov(qword_ptr(RSP, jitMethodsOffset), RSI);

    // -----------------------------------------------
    // Step 2: generate the assembly for the user code
    // -----------------------------------------------
    if (!compileToMachineCode(ir))
        return nullptr;

    // -----------------------------------------------
    // Step 3: return the RSP to the original position
    // -----------------------------------------------
    add(RSP, Immediate(static_cast<std::int64_t>(frameSize)));

    // -------------------------------------------------------
    // Emit the RETURN code that ends the JIT-runtime function
    // -------------------------------------------------------
    ret();

    if (assembler->finalize() != asmjit::Error::kOk)
        return nullptr;

    JitEntrypoint entrypoint = nullptr;
    if (runtime->add(&entrypoint, code.get()) != asmjit::Error::kOk || entrypoint == nullptr)
        return nullptr;

    return std::make_unique<ExecutableCode>(entrypoint, std::move(runtime));
}

void X86Assembler::releaseCompilationData()
{
    jumpLabels.clear();
    assembler.reset();
    code.reset();
    Assembler::releaseCompilationData();
}

// ---------
// Move data
// ---------
void X86Assembler::mov(Register destination, Immediate value)
{
    assembler->mov(toAsmJit(destination), asmjit::imm(static_cast<std::int64_t>(value)));
}

void X86Assembler::mov(Register destination, DwordMemory source)
{
    assembler->mov(toAsmJit(destination), asmjit::x86::dword_ptr(toAsmJit(source.base_register), source.offset));
}

void X86Assembler::mov(Register destination, QwordMemory source)
{
    assembler->mov(toAsmJit(destination), asmjit::x86::qword_ptr(toAsmJit(source.base_register), source.offset));
}

void X86Assembler::mov(DwordMemory destination, Register source)
{
    assembler->mov(asmjit::x86::dword_ptr(toAsmJit(destination.base_register), destination.offset), toAsmJit(source));
}

void X86Assembler::mov(DwordMemory destination, Immediate value)
{
    assembler->mov(
        asmjit::x86::dword_ptr(toAsmJit(destination.base_register), destination.offset),
        asmjit::imm(static_cast<std::int64_t>(value)));
}

void X86Assembler::mov(QwordMemory destination, Register source)
{
    assembler->mov(asmjit::x86::qword_ptr(toAsmJit(destination.base_register), destination.offset), toAsmJit(source));
}

/**
 * @brief LEA Computes the effective address only (without reading the memory at it).
 */
void X86Assembler::lea(Register destination, QwordMemory source)
{
    assembler->lea(toAsmJit(destination), asmjit::x86::qword_ptr(toAsmJit(source.base_register), source.offset));
}

/**
 * @brief Move data between general-purpose and floating-point registers.
 */
void X86Assembler::movq(SimdRegister destination, Register source)
{
    assembler->movq(toAsmJit(destination), toAsmJit(source));
}

// ---------------------------------
// Move scalar floating-point values
// ---------------------------------
void X86Assembler::movsd(SimdRegister destination, QwordMemory source)
{
    assembler->movsd(toAsmJit(destination), asmjit::x86::qword_ptr(toAsmJit(source.base_register), source.offset));
}

void X86Assembler::movsd(QwordMemory destination, SimdRegister source)
{
    assembler->movsd(asmjit::x86::qword_ptr(toAsmJit(destination.base_register), destination.offset), toAsmJit(source));
}

// -------------------------------------------------------------------
// Convert a signed integer to a double-precision floating-point value
// -------------------------------------------------------------------
void X86Assembler::cvtsi2sd(SimdRegister destination, Register source)
{
    assembler->cvtsi2sd(toAsmJit(destination), toAsmJit(source));
}

void X86Assembler::cvtsi2sd(SimdRegister destination, DwordMemory source)
{
    assembler->cvtsi2sd(toAsmJit(destination), asmjit::x86::dword_ptr(toAsmJit(source.base_register), source.offset));
}

// ------------------
// Integer arithmetic
// ------------------
void X86Assembler::add(Register destination, Register source)
{
    assembler->add(toAsmJit(destination), toAsmJit(source));
}

void X86Assembler::add(Register destination, Immediate value)
{
    assembler->add(toAsmJit(destination), asmjit::imm(static_cast<std::int64_t>(value)));
}

void X86Assembler::sub(Register destination, Register source)
{
    assembler->sub(toAsmJit(destination), toAsmJit(source));
}

void X86Assembler::sub(Register destination, Immediate value)
{
    assembler->sub(toAsmJit(destination), asmjit::imm(static_cast<std::int64_t>(value)));
}

void X86Assembler::imul(Register destination, Register source)
{
    assembler->imul(toAsmJit(destination), toAsmJit(source));
}

// -------------------------
// Floating-point arithmetic
// -------------------------
void X86Assembler::addsd(SimdRegister destination, SimdRegister source)
{
    assembler->addsd(toAsmJit(destination), toAsmJit(source));
}

void X86Assembler::subsd(SimdRegister destination, SimdRegister source)
{
    assembler->subsd(toAsmJit(destination), toAsmJit(source));
}

void X86Assembler::mulsd(SimdRegister destination, SimdRegister source)
{
    assembler->mulsd(toAsmJit(destination), toAsmJit(source));
}

void X86Assembler::divsd(SimdRegister destination, SimdRegister source)
{
    assembler->divsd(toAsmJit(destination), toAsmJit(source));
}

// --------------------------
// Function calls and returns
// --------------------------
void X86Assembler::call(Register target)
{
    assembler->call(toAsmJit(target));
}

void X86Assembler::ret()
{
    assembler->ret();
}

// ---------------------------------------------------
// Instruction wrappers used by the SIMD loop emitter.
// ---------------------------------------------------
/** @brief Checks whether the host exposes AVX2 instructions. */
bool X86Assembler::supportsAvx2()
{
    return asmjit::CpuInfo::host().features().x86().has_avx2();
}

/** @brief Reserves an address label for generated code or data. */
X86Assembler::JumpLabel X86Assembler::newJumpLabel()
{
    return assembler->new_label().id();
}

/**
 * @brief Binds the label to the current code offset.
 *
 * When execution jumps to this label, it continues from this position.
*/
void X86Assembler::bind(JumpLabel label)
{
    assembler->bind(asmjit::Label(label));
}

/**
 * @brief Copies/embeds raw data into the generated machine-code buffer.
 *
 * The bytes are placed at the current position in the buffer,
 * immediately after the machine code generated so far.
 *
 * The data becomes part of the generated code buffer, but it is
 * not an instruction and is not executed by the CPU.
 *
 * Example:
 *
 *     const std::int32_t laneOffsets[] = {0, 1, 2, 3};
 *
 *     // Copy the four integers into the generated code buffer.
 *     embed(laneOffsets, sizeof(laneOffsets));
 *
 * The embedded integers occupy 16 bytes in the buffer in this example.
 * Instructions can access the embedded data using its address.
 *
 * @param dataToCopy Pointer to the source data whose bytes will be copied.
 * @param dataSize Number of bytes to copy.
 */
void X86Assembler::embed(const void *dataToCopy, std::size_t dataSize)
{
    assembler->embed(dataToCopy, dataSize);
}

/** @brief Copies a 32-bit integer into the low lane of an XMM register and clears the rest. */
void X86Assembler::vmovd(SimdRegister destination, Register source)
{
    assembler->vmovd(toAsmJit(destination), toAsmJit(source));
}

/** @brief Copies the low 32-bit lane of an XMM register into a general-purpose register. */
void X86Assembler::vmovd(Register destination, SimdRegister source)
{
    assembler->vmovd(toAsmJit(destination), toAsmJit(source));
}

/** @brief Copies all packed double lanes between vector registers. */
void X86Assembler::vmovapd(SimdRegister destination, SimdRegister source)
{
    assembler->vmovapd(toAsmJit(destination), toAsmJit(source));
}

/** @brief Loads four double-precision values from memory into a YMM register. */
void X86Assembler::vmovupd(SimdRegister destination, MemoryOperand source)
{
    assembler->vmovupd(toAsmJit(destination), asmjit::x86::ymmword_ptr(toAsmJit(source.base_register), source.offset));
}

/**
 * @brief Emits an instruction to store four values from a YMM register into a SIMD temporary slot.
 *
 * Each of the four 64-bit lanes is stored in its corresponding memory position.
 * The four values are preserved independently; they are not repeated or combined.
 *
 *  Example:
 *    sourceRegister (YMM0): [3.0, 6.0, 9.0, 12.0]
 *    Memory (SIMD slot):    [3.0, 6.0, 9.0, 12.0]
 *
 * Each SIMD temporary slot occupies 32 bytes (4 64-bit sequential locations).
 */
void X86Assembler::vmovupd(MemoryOperand destination, SimdRegister source)
{
    assembler->vmovupd(
        asmjit::x86::ymmword_ptr(toAsmJit(destination.base_register), destination.offset), toAsmJit(source));
}

/**
 * @brief Loads four double-precision values from data embedded with embed().
 *
 * The label identifies the position of the embedded data.
 */
void X86Assembler::vmovupd(SimdRegister destination, JumpLabel labelOfEmbeddedData)
{
    assembler->vmovupd(toAsmJit(destination), asmjit::x86::ymmword_ptr(asmjit::Label(labelOfEmbeddedData)));
}

/**
 * @brief Loads one double-precision value from data embedded with embed()
 *        and copies it into all four lanes of a YMM register.
 *
 * The label identifies the position of the embedded data.
 */
void X86Assembler::vbroadcastsd(SimdRegister destination, JumpLabel labelOfEmbeddedData)
{
    assembler->vbroadcastsd(toAsmJit(destination), asmjit::x86::qword_ptr(asmjit::Label(labelOfEmbeddedData)));
}

/** @brief Adds corresponding 32-bit lanes and stores the lower 32 bits of the result. */
void X86Assembler::vpaddd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpaddd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief Subtracts corresponding 32-bit lanes and stores the lower 32 bits of the result. */
void X86Assembler::vpsubd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpsubd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief Multiplies corresponding 32-bit lanes and stores the lower 32 bits of the result. */
void X86Assembler::vpmulld(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpmulld(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief ANDs packed integer lanes bit by bit. */
void X86Assembler::vpand(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpand(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Adds four pairs of 32-bit integers.
 *
 * Each pair of 32-bit integers is added independently.

 * If a result is too large to fit in a 32-bit integer, the value
 * starts again from the smallest representable value.
 *
 * Example:
 *   2,147,483,647 + 1 = -2,147,483,648
 *
 * The label identifies the position of the four 32-bit integers
 * embedded with embed().
 */
void X86Assembler::vpaddd(SimdRegister destination, SimdRegister left, JumpLabel right)
{
    assembler->vpaddd(toAsmJit(destination), toAsmJit(left), asmjit::x86::xmmword_ptr(asmjit::Label(right)));
}

/** @brief Compares packed doubles. True lanes become all ones, and false or unordered lanes become zero. */
void X86Assembler::vcmppd(SimdRegister destination, SimdRegister left, SimdRegister right, OrderedComparison condition)
{
    // --------------------------------------------------------
    // Intel's comparison codes:
    //    30 (0x1e): Ordered greater-than.
    //    17 (0x11): Ordered less-than.
    //
    // Ordered comparisons return false if either value is NaN.
    // --------------------------------------------------------
    const auto intelComparisonCode = condition == OrderedComparison::Greater ? 0x1e : 0x11;
    assembler->vcmppd(toAsmJit(destination), toAsmJit(left), toAsmJit(right), intelComparisonCode);
}

/** @brief Extracts the upper 128 bits of a 256-bit YMM register into a 128-bit XMM register. */
void X86Assembler::vextracti128(SimdRegister destination, SimdRegister source)
{
    // Selector 0 extracts the lower 128 bits.
    // Selector 1 extracts the upper 128 bits.
    assembler->vextracti128(toAsmJit(destination), toAsmJit(source), 1);
}

/**
 * @brief Shifts the bytes in a 128-bit XMM register to the right.
 *
 * Bytes shifted out of the register are discarded.
 * Empty positions are filled with zeros.
 *
 * Example (shifting right by 2 bytes):
 *
 * Before: [A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P]
 * After:  [0, 0, A, B, C, D, E, F, G, H, I, J, K, L, M, N]
 *
 * @param bytes Number of bytes to shift.
 */
void X86Assembler::vpsrldq(SimdRegister destination, SimdRegister source, std::uint8_t bytes)
{
    assembler->vpsrldq(toAsmJit(destination), toAsmJit(source), bytes);
}

/**
 * @brief Extracts the sign bit of each of the four double values into the low bits of the int destination.
 *
 * Each sign bit is copied into one of the four lowest bits
 * of the integer destination register.
 *
 * A negative value has sign bit 1.
 * A positive value has sign bit 0.
 *
 * Example:
 *
 *   YMM0 = [ -1.0,  2.0,  3.0,  4.0 ]
 *   Result: 0001 (binary) = 1 (decimal)
 */
void X86Assembler::vmovmskpd(Register destination, SimdRegister source)
{
    assembler->vmovmskpd(toAsmJit(destination), toAsmJit(source));
}

/**
 * @brief Compares two values and updates CPU flags for conditional jumps.
 *
 * Example:
 *   cmp(5, 5)  -> sets the zero flag (equal).
 *   cmp(5, 3)  -> sets flags indicating that the first value is greater.
 *   cmp(3, 5)  -> sets flags indicating that the first value is smaller.
 *
 * The comparison does not change either value.
 */
void X86Assembler::cmp(Register left, Immediate right)
{
    assembler->cmp(toAsmJit(left), asmjit::imm(static_cast<std::int64_t>(right)));
}

/**
 * @brief Performs a bitwise AND to update CPU flags without changing either operand.
 */
void X86Assembler::test(Register left, Register right)
{
    assembler->test(toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Clears the upper 128 bits of all 16 YMM registers (YMM0–YMM15).
 *
 * The lower 128 bits (XMM0–XMM15) remain unchanged.
 *
 * This is useful before returning from AVX-generated code to code
 * that may use legacy SSE instructions. It avoids potential
 * performance penalties on older Intel processors.
 *
 * Example:
 *                                    XMM
 *   Before: YMM0 = [ upper data | lower data ]
 *   After:  YMM0 = [     0      | lower data ]
 */
void X86Assembler::vzeroupper()
{
    assembler->vzeroupper();
}

/**
 * @brief Copies the lowest 32-bit integer into all four positions of an XMM register.
 *
 * Example:
 *
 *   Before:
 *     XMM1 = [ 10, 20, 30, 40 ]
 *
 *   After:
 *     XMM0 = [ 10, 10, 10, 10 ]
 *
 * The value in the lowest 32 bits of XMM1 is copied into all four positions.
 */
void X86Assembler::vpbroadcastd(SimdRegister destination, SimdRegister source)
{
    assembler->vpbroadcastd(toAsmJit(destination), toAsmJit(source));
}

/**
 * @brief Converts four signed 32-bit integers in an XMM register into four doubles in a YMM register.
 *
 * Example:
 *
 *   Before:
 *     XMM1 = [ 10, -20, 30, -40 ]
 *
 *   After:
 *     YMM0 = [ 10.0, -20.0, 30.0, -40.0 ]
 *
 * Each integer is converted into a double-precision floating-point value.
 */
void X86Assembler::vcvtdq2pd(SimdRegister destination, SimdRegister source)
{
    assembler->vcvtdq2pd(toAsmJit(destination), toAsmJit(source));
}

/** @brief dest = left + right (4 doubles) */
void X86Assembler::vaddpd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vaddpd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief dest = left - right (4 doubles) */
void X86Assembler::vsubpd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vsubpd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief dest = left * right (4 doubles) */
void X86Assembler::vmulpd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vmulpd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief dest = left / right (4 doubles) */
void X86Assembler::vdivpd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vdivpd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Performs a bitwise AND on packed double-precision values.
 *
 * Each bit in the result is 1 only when the corresponding bits
 * in both input vectors are 1.
 *
 * Example (one 64-bit lane):
 *
 *   Left:   11110000
 *   Right:  00111100
 *           --------
 *   Result: 00110000
 *
 * This can be used with a mask to clear selected lanes (ymm12).
 *
 * vandpd: left AND right
 * vandnpd: NOT left AND right
 */
void X86Assembler::vandpd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vandpd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/** @brief Inverts the left vector and ANDs it with the right vector. */
/**
 * @brief Inverts every bit in the left vector and performs a bitwise AND with the right vector.
 *
 * Each result bit is 1 only when the corresponding bit in the
 * left vector is 0 and the corresponding bit in the right vector is 1.
 *
 * Example (one 8-bit portion):
 *
 *   Left:        11110000
 *   Inverted:    00001111
 *   Right:       00111100
 *                --------
 *   Result:      00001100
 *
 * This is useful for keeping bits selected by the right mask but not by the left mask.
 *
 * vandpd: left AND right
 * vandnpd: NOT left AND right
 */
void X86Assembler::vandnpd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vandnpd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Performs a bitwise XOR on two vectors.
 *
 * XORing a vector with itself always produces zero.
 *   1 xor 1 = 0
 *   0 xor 0 = 0
 *
 * This is useful for clearing a register.
 */
void X86Assembler::vpxor(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpxor(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Compares packed 32-bit integers for equality.
 *
 * dest = left == right
 *
 * Each pair of integers is compared independently:
 * - Equal values produce 0xFFFFFFFF (all 32 bits set to 1).
 * - Different values produce 0x00000000 (all 32 bits set to 0).
 *
 * Example (four 32-bit lanes):
 *
 *   Left:   [ 10, 20, 30, 40 ]
 *   Right:  [ 10, 99, 30, 50 ]
 *   Result: [ -1,  0, -1,  0 ]
 *
 * -1 means equal; 0 means different.
 *
 * Because:
 *   -1 = 11111111 11111111 11111111 11111111
 *    0 = 00000000 00000000 00000000 00000000
 */
void X86Assembler::vpcmpeqd(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpcmpeqd(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Subtracts corresponding pairs of 64-bit integers.
 *
 * dest = left - right
 *
 * Each pair is subtracted independently.
 *
 * If a result is smaller than the minimum representable 64-bit integer,
 * it starts again from the largest representable value.
 *
 * Example:
 *
 *   Left:   -9,223,372,036,854,775,808
 *   Right:  1
 *   Result:  9,223,372,036,854,775,807
 *
 * This operation works on the bits and does not raise an overflow exception.
 */
void X86Assembler::vpsubq(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpsubq(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Adds corresponding pairs of 64-bit integers.
 *
 * Each pair is added independently.
 *
 * If a result is larger than the maximum representable 64-bit integer,
 * it starts again from the smallest representable value.
 *
 * Example:
 *
 *   Left:   9,223,372,036,854,775,807
 *   Right:  1
 *   Result: -9,223,372,036,854,775,808
 *
 * This operation works on the bits and does not raise an overflow exception.
 */
void X86Assembler::vpaddq(SimdRegister destination, SimdRegister left, SimdRegister right)
{
    assembler->vpaddq(toAsmJit(destination), toAsmJit(left), toAsmJit(right));
}

/**
 * @brief Jumps to the target if the unsigned comparison is above or equal (>=).
 *
 * Uses the CPU flags set by a previous comparison, such as cmp.
 *
 * Example:
 *
 *   cmp(5, 5);
 *   jae(target);  // Jumps because 5 >= 5.
 *
 *   cmp(3, 5);
 *   jae(target);  // Does not jump because 3 >= 5 returns false.
 */
void X86Assembler::jae(JumpLabel jumpTarget)
{
    assembler->jae(asmjit::Label(jumpTarget));
}

/**
 * @brief Jumps to the target if the first unsigned value is above/greater than the second.
 *
 * Uses the CPU flags set by a previous comparison, such as cmp.
 *
 * Example:
 *
 *   cmp(5, 3);
 *   ja(target);  // Jumps because 5 > 3.
 *
 *   cmp(3, 5);
 *   ja(target);  // Does not jump because 3 > 5 returns false.
 */
void X86Assembler::ja(JumpLabel jumpTarget)
{
    assembler->ja(asmjit::Label(jumpTarget));
}

/**
 * @brief Jumps to the target if the two values compared by cmp are equal (zero flag is set).
 *
 * The zero flag indicates that two values are equal.
 *
 * Example:
 *
 *   cmp(5, 5);
 *   jz(target);  // Jumps because the values are equal.
 *
 *   cmp(5, 3);
 *   jz(target);  // Does not jump because the values are different.
 *
 * The zero flag can be set by instructions such as cmp and test.
 */
void X86Assembler::jz(JumpLabel jumpTarget)
{
    assembler->jz(asmjit::Label(jumpTarget));
}

/**
 * @brief Jumps to the target if the two values compared by cmp are different.
 *
 * Example:
 *
 *   cmp(5, 3);
 *   jnz(target);  // Jumps because 5 differs from 3.
 *
 *   cmp(5, 5);
 *   jnz(target);  // Does not jump because 5 equals 5.
 */
void X86Assembler::jnz(JumpLabel jumpTarget)
{
    assembler->jnz(asmjit::Label(jumpTarget));
}

/** @brief Jump unconditionally to a label. */
void X86Assembler::jmp(JumpLabel jumpTarget)
{
    assembler->jmp(asmjit::Label(jumpTarget));
}

} // namespace jit
