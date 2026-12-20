#pragma once

#include <memory>

#include <asmjit/x86.h>

#include "jit/assembler/assembler.hpp"

namespace jit
{

/**
 * @brief x86-64 code generator built on top of asmjit.
 *
 * It receives platform-independent IR and emits native x86-64 instructions.
 * No x86-specific type leaks into the IR, the parser or the JIT engine.
 */
class X86Assembler : public Assembler
{
public:
    const char *name() const override
    {
        return "x86-64";
    }

    std::unique_ptr<ExecutableCode> assemble(const IR &ir) override;

    void releaseCompilationData() override;

private:
    std::unique_ptr<asmjit::CodeHolder> code;
    std::unique_ptr<asmjit::x86::Assembler> assembler;
    std::vector<asmjit::Label> jumpLabels;

    void ensureJumpLabelExistsUpTo(std::uint32_t index);

protected:
    bool emitSimdLoopSum(const SimdLoopPlan &plan) override;
    bool canEmitIntegerSum(const IntegerSumPlan &plan) const override;
    bool emitIntegerSum(const IntegerSumPlan &plan) override;
    bool canEmitDoubleSum(const DoubleSumPlan &plan) const override;
    bool emitDoubleSum(const DoubleSumPlan &plan) override;

    // ---------
    // Move data
    // ---------
    void mov(Register destination, Immediate value) override;
    void mov(Register destination, DwordMemory source) override;
    void mov(Register destination, QwordMemory source) override;
    void mov(DwordMemory destination, Register source) override;
    void mov(DwordMemory destination, Immediate value) override;
    void mov(QwordMemory destination, Register source) override;
    void lea(Register destination, QwordMemory source) override;

    /**
     * @brief Move data from general-purpose to floating-point registers.
     */
    void movq(SimdRegister destination, Register source) override;

    // ---------------------------------
    // Move scalar floating-point values
    // ---------------------------------
    void movsd(SimdRegister destination, QwordMemory source) override;
    void movsd(QwordMemory destination, SimdRegister source) override;

    // -------------------------------------------------------------------
    // Convert a signed integer to a double-precision floating-point value
    // -------------------------------------------------------------------
    void cvtsi2sd(SimdRegister destination, Register source) override;
    void cvtsi2sd(SimdRegister destination, DwordMemory source) override;

    // ------------------
    // Integer arithmetic
    // ------------------
    void add(Register destination, Register source) override;
    void add(Register destination, Immediate value) override;
    void sub(Register destination, Register source) override;
    void sub(Register destination, Immediate value) override;
    void imul(Register destination, Register source) override;

    // -------------------------
    // Floating-point arithmetic
    // -------------------------
    void addsd(SimdRegister destination, SimdRegister source) override;
    void subsd(SimdRegister destination, SimdRegister source) override;
    void mulsd(SimdRegister destination, SimdRegister source) override;
    void divsd(SimdRegister destination, SimdRegister source) override;

    // --------------------------
    // Function calls and returns
    // --------------------------
    void call(Register target) override;
    void ret() override;

    // -----------------
    // Control flow
    // -----------------
    void markJumpTarget(std::uint32_t index) override;
    void jump(std::uint32_t target) override;
    void jumpIfZero(Register condition, std::uint32_t target) override;
    void jumpIfTypeIsNot(Register base, MemoryOffset offset, std::uint16_t mask, std::uint32_t jumpTarget) override;
    void jumpIfNotGreater(SimdRegister left, SimdRegister right, std::uint32_t jumpTarget) override;
    void compareDoubles(SimdRegister left, SimdRegister right) override;
    void setComparisonResult(JitCondition condition, Register destination) override;
    void compareInts(Register left, Register right) override;
    void setIntComparisonResult(JitCondition condition, Register destination) override;

    // ------------------------------------------------------------
    // General-purpose register comparisons
    // `cmd` nad `test` update CPU flags used by conditional jumps.
    // ------------------------------------------------------------
    void cmp(Register left, Immediate right);
    void test(Register left, Register right);

    // ------------------------------------------------------
    // Conditional jumps based on the results of cmp and test.
    // jmp is an unconditional jump.
    // ------------------------------------------------------
    using JumpLabel = std::uint32_t;
    void jae(JumpLabel jumpTarget);
    void ja(JumpLabel jumpTarget);
    void jz(JumpLabel jumpTarget);
    void jnz(JumpLabel jumpTarget);
    void jmp(JumpLabel jumpTarget);

private:
    // ----------------------------------
    // SIMD/AVX2 support and jump labels
    // ----------------------------------
    static bool supportsAvx2();
    JumpLabel newJumpLabel();
    void bind(JumpLabel label);
    void embed(const void *dataToCopy, std::size_t dataSize);

    // --------------------------------------------------
    // Move data between SIMD/vector registers and memory
    // --------------------------------------------------
    void vmovd(SimdRegister destination, Register source);
    void vmovd(Register destination, SimdRegister source);
    void vmovapd(SimdRegister destination, SimdRegister source);
    void vmovupd(SimdRegister destination, MemoryOperand source);
    void vmovupd(MemoryOperand destination, SimdRegister source);
    void vmovupd(SimdRegister destination, JumpLabel labelOfEmbeddedData);

    // -------------------------------------------------------------------
    // Broadcast one value to multiple lanes
    //
    // A SIMD lane is one of the individual positions inside a SIMD vector.
    // With AVX2, a 256-bit vector can hold four double values (4 lanes)
    //      256 bits = 4 × 64 bits
    // -------------------------------------------------------------------
    void vbroadcastsd(SimdRegister destination, JumpLabel labelOfEmbeddedData);
    void vpbroadcastd(SimdRegister destination, SimdRegister source);

    // ---------------------------------------------------------
    // Convert four 32-bit integers into four 64-bit doubles
    // (four values processed in parallel using a YMM register)
    // ---------------------------------------------------------
    void vcvtdq2pd(SimdRegister destination, SimdRegister source);

    // ----------------------------------------------------
    // SIMD comparisons and extraction of four-lane results
    // ----------------------------------------------------
    enum class OrderedComparison
    {
        Less,
        Greater
    };
    void vcmppd(SimdRegister destination, SimdRegister left, SimdRegister right, OrderedComparison condition);
    void vpcmpeqd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vextracti128(SimdRegister destination, SimdRegister source);
    void vpsrldq(SimdRegister destination, SimdRegister source, std::uint8_t bytes);
    void vmovmskpd(Register destination, SimdRegister source);

    // -------------------------------
    // SIMD arithmetic (4 doubles)
    //    destination = left op right
    // -------------------------------
    void vaddpd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vsubpd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vmulpd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vdivpd(SimdRegister destination, SimdRegister left, SimdRegister right);

    // ----------------------------------
    // SIMD Bitwise operations (4 lanes)
    // ----------------------------------
    void vandpd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vandnpd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vpxor(SimdRegister destination, SimdRegister left, SimdRegister right);

    // -----------------------------------------------------------
    // Integer arithmetic on packed values (8 32-bit ints at once)
    // -----------------------------------------------------------
    void vpaddd(SimdRegister destination, SimdRegister left, JumpLabel right);
    void vpaddd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vpsubd(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vpmulld(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vpand(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vpsubq(SimdRegister destination, SimdRegister left, SimdRegister right);
    void vpaddq(SimdRegister destination, SimdRegister left, SimdRegister right);

    // --------------------------
    // Clear upper SIMD registers
    // --------------------------
    void vzeroupper();
};

static asmjit::x86::Gp toAsmJit(Register reg)
{
    using namespace asmjit::x86;

    switch (reg)
    {
    case Register::RAX:
        return rax;
    case Register::EAX:
        return eax;
    case Register::RBX:
        return rbx;
    case Register::RCX:
        return rcx;
    case Register::ECX:
        return ecx;
    case Register::RDX:
        return rdx;
    case Register::EDX:
        return edx;
    case Register::RSI:
        return rsi;
    case Register::RDI:
        return rdi;
    case Register::EDI:
        return edi;
    case Register::R8:
        return asmjit::x86::r8;
    case Register::R9:
        return asmjit::x86::r9;
    case Register::R8D:
        return r8d;
    case Register::R10D:
        return r10d;
    case Register::R11D:
        return r11d;
    case Register::RBP:
        return rbp;
    case Register::RSP:
        return rsp;

    default:
        throw std::invalid_argument("Register is not a general-purpose x86_64 register");
    }
}

static asmjit::x86::Vec toAsmJit(SimdRegister reg)
{
    using namespace asmjit::x86;

    switch (reg)
    {
    case SimdRegister::XMM0:
        return xmm0;
    case SimdRegister::XMM1:
        return xmm1;
    case SimdRegister::XMM2:
        return xmm2;
    case SimdRegister::XMM4:
        return xmm4;

    case SimdRegister::XMM12:
        return xmm12;
    case SimdRegister::XMM13:
        return xmm13;
    case SimdRegister::XMM14:
        return xmm14;
    case SimdRegister::XMM15:
        return xmm15;

    case SimdRegister::XMM3:
        return xmm3;

    case SimdRegister::YMM0:
        return ymm0;

    case SimdRegister::YMM1:
        return ymm1;

    case SimdRegister::YMM2:
        return ymm2;
    case SimdRegister::YMM3:
        return ymm3;
    case SimdRegister::YMM4:
        return ymm4;
    case SimdRegister::YMM5:
        return ymm5;
    case SimdRegister::YMM6:
        return ymm6;
    case SimdRegister::YMM7:
        return ymm7;
    case SimdRegister::YMM8:
        return ymm8;
    case SimdRegister::YMM9:
        return ymm9;
    case SimdRegister::YMM10:
        return ymm10;
    case SimdRegister::YMM11:
        return ymm11;

    case SimdRegister::YMM12:
        return ymm12;

    case SimdRegister::YMM13:
        return ymm13;
    case SimdRegister::YMM14:
        return ymm14;
    case SimdRegister::YMM15:
        return ymm15;

    default:
        throw std::invalid_argument("Unsupported x86-64 SIMD register");
    }
}

} // namespace jit
