#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "compiler/ir.hpp"
#include "executable_code.hpp"
#include "operands/immediate.hpp"
#include "operands/memory.hpp"
#include "operands/register.hpp"
#include "slot.hpp"

namespace jit
{

/**
 * @brief Maps each compiled chunk to its runtime CALL target id.
 */
using ChunkId = std::uint32_t;
using ChunksMap = std::unordered_map<const IR *, ChunkId>;

/**
 * @brief Memory position, measured in bytes, relative to the stack pointer.
 *
 * We use a 32-bit integer because x86-64 instructions encode
 * this offset using at most 32 bits.
 */
using MemoryOffset = std::int32_t;

/**
 * @brief Platform-independent conditions used by compare-and-jump helpers.
 *
 * The order matches the six compare-and-jump opcodes in each group
 * defined in opcode.hpp.
 */
enum class JitCondition : std::uint8_t
{
    Equal,
    NotEqual,
    Less,
    LessEqual,
    Greater,
    GreaterEqual,
};

/**
 * @brief Each JIT slot occupies 8 bytes (64 bits)
 *
 * This constant refers to a slot in the JIT's runtime stack, not to the
 * `Slot` struct used by the compiler when generating machine code.
 */
inline constexpr std::size_t JIT_SLOT_SIZE_BYTES = sizeof(std::uint64_t); // = (8 bytes, 64 bits)

/**
 * @brief Assembler Interface.
 *
 * An assembler receives platform-independent IR and either translates the whole
 * program to native code or reports that it cannot handle it. Assemblers are
 * deliberately unaware of the parser, the AST and the VM: the only contract
 * between the compiler and an assembler is `IR`.
 *
 * The x86_64 assembler is the first implementation. An arm64 assembler will be
 * added later without touching the parser, the IR or the JIT engine.
 */
class Assembler
{
public:
    /**
     * @brief Human-readable assembler name (used by diagnostics/tests).
     */
    virtual const char *name() const = 0;

    /**
     * @brief Assemble @p ir, or returns nullptr when it uses an operation this
     * assembler does not implement yet.
     *
     * Returning nullptr is the normal fallback path: the JIT engine then runs
     * the same IR on the bytecode VM, so `--jit` never rejects a program.
     */
    virtual std::unique_ptr<ExecutableCode> assemble(const IR &ir) = 0;

    /**
     * @brief Sets the ids used by CALL instructions in the chunks being
     * compiled.
     *
     * The JIT engine assigns one id per reachable chunk and later uses the
     * same ids to fill JitContext::jitMethods. The map only needs to stay
     * alive while chunks are assembled; call releaseCompilationData() before
     * execution starts.
     */
    void setChunksMap(const ChunksMap &targets)
    {
        chunksMap = &targets;
    }

    void setNoSimd(bool isItEnabled)
    {
        noSimd = isItEnabled;
    }

    void setPrintIr(bool isItEnabled)
    {
        printIr = isItEnabled;
    }

    /**
     * @brief Releases data that is only needed while generating machine code.
     */
    virtual void releaseCompilationData();

    virtual ~Assembler() = default;

protected:
    /** @brief print the Intermediate Representation (IR)? */
    bool printIr = false;
    bool noSimd = false;

    /**
     * @brief Validates @p ir and computes the maximum native stack depth.
     *
     * Assemblers call this before emitting the machine code so the
     * stack frame is large enough for every intermediate value.
     */
    bool validateSupportedJitOperations(const IR &ir, std::size_t &maxSlots);

    /**
     * @brief Compile @p ir (Intermediate Representation) to machine code.
     *
     * Implemented once in assembler.cpp so every backend shares the same
     * platform-independent stack-machine translation.
     */
    bool compileToMachineCode(const IR &ir);

    /**
     * @brief Generates AVX2 instructions to execute a planned loop using SIMD.
     *
     * Each SIMD lane processes an independent method invocation.
     *
     * A SIMD lane is one of the individual positions inside a SIMD vector.
     * With AVX2, a 256-bit vector can hold four double values:
     *      256 bits = 4 × 64 bits

              AVX2 vector (256 bits)
        ┌────────┬────────┬────────┬────────┐
        │ Lane 0 │ Lane 1 │ Lane 2 │ Lane 3 │
        │  64bit │  64bit │  64bit │  64bit │
        └────────┴────────┴────────┴────────┘

        Each lane processes a different method invocation, independently of the others.
        For example, if the loop calls a method for indexes 0 through 3:
            Lane 0 → method(0)
            Lane 1 → method(1)
            Lane 2 → method(2)
            Lane 3 → method(3)

     * On success, the backend writes the accumulated result to its local slot.
     *
     * Returns false without emitting any instructions when SIMD execution
     * is disabled or the processor does not support AVX2.
     */
    virtual bool emitSimdLoopSum(const SimdLoopPlan &plan)
    {
        return false;
    }

    virtual bool canEmitIntegerSum(const IntegerSumPlan &) const
    {
        return false;
    }
    virtual bool emitIntegerSum(const IntegerSumPlan &)
    {
        return false;
    }

    virtual bool canEmitDoubleSum(const DoubleSumPlan &) const
    {
        return false;
    }
    virtual bool emitDoubleSum(const DoubleSumPlan &)
    {
        return false;
    }

    bool emitPushAndStoreGlobal(std::uint32_t globalSlot, const Slot &value);

    /**
     * @brief Stores a value already placed in the first operand stack slot.
     *
     * Used by SIMD loop.
     *
     * Adds the value's type to the compiler's operand stack tracking and
     * uses the ordinary local-store emitter to save it in the requested
     * local variable.
     *
     * The machine code for the value must already be in operand stack slot zero.
     */
    bool emitStoreLocalFromOperandStack(std::uint32_t localSlot, const Slot &value);

    // ---------
    // Move data
    // ---------
    virtual void mov(Register destination, Immediate value) = 0;
    virtual void mov(Register destination, DwordMemory source) = 0;
    virtual void mov(Register destination, QwordMemory source) = 0;
    virtual void mov(DwordMemory destination, Register source) = 0;
    virtual void mov(DwordMemory destination, Immediate value) = 0;
    virtual void mov(QwordMemory destination, Register source) = 0;
    virtual void lea(Register destination, QwordMemory source) = 0;

    /**
     * @brief Move data from a general-purpose register to an XMM register.
     */
    virtual void movq(SimdRegister destination, Register source) = 0;

    // ---------------------------------
    // Move scalar floating-point values
    // ---------------------------------
    virtual void movsd(SimdRegister destination, QwordMemory source) = 0;
    virtual void movsd(QwordMemory destination, SimdRegister source) = 0;

    // -------------------------------------------------------------------
    // Convert a signed integer to a double-precision floating-point value
    // -------------------------------------------------------------------
    virtual void cvtsi2sd(SimdRegister destination, Register source) = 0;
    virtual void cvtsi2sd(SimdRegister destination, DwordMemory source) = 0;

    // ------------------
    // Integer arithmetic
    // ------------------
    virtual void add(Register destination, Register source) = 0;
    virtual void add(Register destination, Immediate source) = 0;
    virtual void sub(Register destination, Register source) = 0;
    virtual void sub(Register destination, Immediate value) = 0;
    virtual void imul(Register destination, Register source) = 0;

    // -------------------------
    // Floating-point arithmetic
    // -------------------------
    virtual void addsd(SimdRegister destination, SimdRegister source) = 0;
    virtual void subsd(SimdRegister destination, SimdRegister source) = 0;
    virtual void mulsd(SimdRegister destination, SimdRegister source) = 0;
    virtual void divsd(SimdRegister destination, SimdRegister source) = 0;

    // --------------------------
    // Function calls and returns
    // --------------------------
    virtual void call(Register target) = 0;
    virtual void ret() = 0;

    // -------------
    // Control flow
    // -------------
    virtual void markJumpTarget(std::uint32_t index) = 0;
    virtual void jump(std::uint32_t target) = 0;
    virtual void jumpIfZero(Register condition, std::uint32_t target) = 0;
    virtual void jumpIfTypeIsNot(
        Register localsAddress,
        MemoryOffset typeFlagsOffset,
        std::uint16_t requiredTypeFlag,
        std::uint32_t jumpTarget) = 0;
    virtual void jumpIfNotGreater(SimdRegister left, SimdRegister right, std::uint32_t jumpTarget) = 0;
    virtual void compareDoubles(SimdRegister left, SimdRegister right) = 0;
    virtual void setComparisonResult(JitCondition condition, Register destination) = 0;
    virtual void compareInts(Register left, Register right) = 0;
    virtual void setIntComparisonResult(JitCondition condition, Register destination) = 0;

    /**
    * @brief The distance, in bytes, from RSP to the memory location where we store the JitContext*.
    *
    * X86Assembler::assemble sets this offset before calling compileToMachineCode()
    *
    * The JIT value slots start at offset 0.
    * The JitContext pointer is stored immediately after the last value slot.
    * Example:
    *   RSP
        |
        +---------------------------+
        | Value slot 0 (8 bytes)    | Offset 0
        +---------------------------+
        | Value slot 1 (8 bytes)    | Offset 8
        +---------------------------+
        | Value slot 2 (8 bytes)    | Offset 16
        +---------------------------+
        | Value slot 3 (8 bytes)    | Offset 24
        +---------------------------+
        | JitContext* (8 bytes)     | Offset 32  <-- jitContextOffset
        +---------------------------+
    */
    MemoryOffset jitContextOffset = 0;

    /**
     * @brief Offset of the current frame's locals base in the JIT stack.
     */
    MemoryOffset jitMethodsOffset = 0;

private:
    std::vector<Slot> jitCompilationStack;
    std::vector<JitValueType> globalVariableTypes;
    std::vector<JitValueType> localVariableTypes;
    std::vector<bool> localsToReadFromStack;
    std::vector<bool> globalsToReadFromStack;
    const IR *ir = nullptr;
    std::uint32_t nextInternalJumpLabel = 0;

    void emitLoadCurrentMethodBaseSlotAddressIntoRDX();
    static MemoryOffset typeFlagsOffset(std::uint32_t slot);
    static QwordMemory doubleValueOffset(Register baseRegister, std::uint32_t slot);
    static DwordMemory intValueOffset(Register baseRegister, std::uint32_t slot);
    const ChunksMap *chunksMap = nullptr;

    bool validateJitStack(const IR &ir, std::size_t &maxSlots, bool hasJump, bool &foundValueStore);

    void pushSlot(const Slot &slot)
    {
        jitCompilationStack.push_back(slot);
    }
    static std::int32_t offsetOf(std::size_t byteOffset);
    bool emitPushLiteral(const Instruction &instruction);
    /**
     * @brief RDI contains the first arg of functions
     *
     * Loads the JitContext for the JitRuntime* functions when storing/reading globals.
     */
    void loadJitContextPointerIntoRDI();
    void recordGlobalVarType(std::uint32_t index, JitValueType valueType);
    bool emitStoreGlobal(const Instruction &instruction);
    bool emitReadGlobal(const Instruction &instruction);
    void recordLocalVarType(std::uint32_t index, JitValueType valueType);
    bool emitStoreLocal(const Instruction &instruction);
    bool emitReadLocal(const Instruction &instruction);

    // ----------------
    // Fused operations
    // ----------------
    static bool isFusedLocalOperation(OpCode opcode);
    /**
     * @brief Finds fused local variables whose values must be read as Value objects
     *  rather than directly as integers or doubles.
     */
    static std::vector<bool> findFusedLocalsToReadFromStack(const IR &ir);
    static JitValueType readVarType(
        std::uint32_t slot, const std::vector<JitValueType> &types, const std::vector<bool> &varsToReadAsValues);
    static bool validateFusedLocalOperation(
        const IR &ir,
        std::size_t index,
        std::vector<Slot> &stack,
        std::vector<JitValueType> &localTypes,
        const std::vector<bool> &localsToReadFromStack);
    bool emitExecuteFusedLocalOperation(std::size_t instructionIndex);
    bool emitDirectFusedDoubleOperation(
        std::size_t instructionIndex,
        JitValueType stackValueType,
        MemoryOffset stackOffset,
        JitValueType destinationType,
        std::uint32_t useCppHelperLabel,
        bool &mustCheckTypeAtRuntime);

    bool emitCreateInstance();
    bool emitCall(const Instruction &instruction);
    bool emitReturn();

    // -----------
    // Conditionals
    // -----------
    bool emitJump(const Instruction &instruction);
    bool emitJumpIfFalse(const Instruction &instruction);
    bool emitComparisonBranch(const Instruction &instruction, std::uint32_t target);
    static bool isComparisonBranch(OpCode opcode);

    // -----------------
    // Repeat statements
    // -----------------
    bool emitAddLiteralToLocal(const Instruction &instruction);
    bool emitRepeatNTimes(const Instruction &instruction);

    void loadNumberFromMemoryToSimd(const SimdRegister &simdRegister, const Slot &slot, MemoryOffset offset);
    void loadNumberToSimd(const SimdRegister &simdRegister, const Slot &slot);
    static bool isArithmetic(OpCode opcode);

    /**
     * @brief True for the numeric comparisons: ==, !=, <, <=, >, >=
     *
     * These are the plain comparison opcodes, not the fused compare-and-jump
     * forms used by conditionals and loops.
     */
    static bool isComparison(OpCode opcode);

    /**
     * @brief Emits a numeric comparison and replaces the two operand slots
     * with an int result (0 for false, 1 for true).
     */
    bool emitComparison(OpCode opcode);

    static bool isFusedOpForRightLiteral(OpCode opcode, OpCode &operation);
    bool emitArithmeticOperation(
        OpCode opcode,
        const Slot &left,
        MemoryOffset leftOffset,
        const Slot &right,
        const bool isRightOperandInMemory,
        MemoryOffset rightOffset,
        Slot &result);
    bool emitBinaryArithmeticOperation(OpCode opcode);
    void emitAddStackValues(const Slot &left, const Slot &right, MemoryOffset leftOffset);
    bool emitFusedLiteralRight(OpCode base, const Instruction &instruction);
    bool emitPrint();
    bool emitWait();
};

Value readFromStack(const JitContext &context, const void *address, JitValueType type);
void writeToStack(JitContext &context, void *address, JitValueType type, Value result);

inline std::uint32_t extractLower16Bits(std::uint32_t value)
{
    // -----------------------------------------------------------
    // Each hexadecimal is 4 bits (0xF = 1111 -> 0xFFFF = 16 bits)
    //
    //      value:  10101010 11001100 11110000 00001111
    //      mask:   00000000 00000000 11111111 11111111
    //              -----------------------------------
    //      result: 00000000 00000000 11110000 00001111
    // -----------------------------------------------------------
    return value & 0xFFFF;
}

inline std::uint32_t extractUpper16Bits(std::uint32_t value)
{
    // ----------------------------------------------------------------
    // Shift the upper 16 bits to the right, removing the lower 16 bits.
    //
    //      value:  10101010 11001100 11110000 00001111
    //              -----------------------------------
    //       >> 16: 00000000 00000000 10101010 11001100
    // ----------------------------------------------------------------
    return value >> 16;
}

inline std::uint32_t pack16Bits(std::uint32_t lower, std::uint32_t upper)
{
    // ----------------------------------------------------------------
    // Place the lower 16 bits in the low half and the upper 16 bits in
    // the high half.
    //
    //      lower:  00000000 00000000 11110000 00001111
    //      upper:  00000000 00000000 10101010 11001100
    //              -----------------------------------
    //      result: 10101010 11001100 11110000 00001111
    // ----------------------------------------------------------------
    return extractLower16Bits(lower) | (extractLower16Bits(upper) << 16);
}

inline std::uint32_t extractLower8Bits(std::uint32_t value)
{
    return value & 0xFF;
}

inline std::uint32_t extractMiddle16Bits(std::uint32_t value)
{
    return (value >> 8) & 0xFFFF;
}

inline std::uint32_t extractUpper8Bits(std::uint32_t value)
{
    return (value >> 24) & 0xFF;
}

} // namespace jit
