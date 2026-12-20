#include "double_sum_plan.hpp"

#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

#include "ast/stmt/create_var_stmt.hpp"

using jit::FloatingSimdOperand;

std::string DoubleSumPlan::describe() const
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    const char *scope = loopDetails.scope == CountedSumScope::MethodLocals ? "local" : "global";

    const auto printOperand = [&](const jit::FloatingSimdOperand &operand)
    {
        if (operand.isConstant)
            out << operand.constant;
        else
            out << "slot[" << operand.slot << ']';

        out << (operand.isDouble ? " (double)" : " (int)");
    };

    out << "    index " << loopDetails.indexName << " (" << scope << " slot " << loopDetails.indexSlot << ") starts at "
        << loopDetails.initialIndex << ", iterations=" << loopDetails.iterationCount << '\n'
        << "    AVX2 lanes per batch=" << laneCount << ", full batches=" << loopDetails.iterationCount / laneCount
        << ", valid lanes in final partial batch=" << loopDetails.iterationCount % laneCount << '\n'
        << "    accumulator " << loopDetails.accumulatorName << " (" << scope << " slot " << loopDetails.accumulatorSlot
        << ") starts at " << initialAccumulatorValue << '\n';

    if (tempSlotCount <= SumLoopRegisters::temporaryCount + 1)
    {
        out << "    Planned AVX2 register assignments:\n"
            << "      slot[0] -> ymm" << SumLoopRegisters::index << " # " << loopDetails.indexName << '\n';

        for (const auto &operation : operations)
        {
            const auto slot = operation.resultSlot;
            out << "      slot[" << slot << "] -> ymm" << SumLoopRegisters::firstTemporary + slot - 1;
            if (!operation.destinationVarname.empty())
                out << " # " << operation.destinationVarname;

            out << '\n';
        }

        out << "      running total -> xmm" << SumLoopRegisters::total << " # " << loopDetails.accumulatorName << '\n';
    }

    std::vector<std::string> sourceExpressions(tempSlotCount);
    const auto sourceOperand = [&](const FloatingSimdOperand &operand) -> std::string
    {
        if (!operand.sourceVarname.empty())
            return operand.sourceVarname;

        if (!operand.isConstant)
            return operand.slot == 0 ? loopDetails.indexName : sourceExpressions[operand.slot];

        std::ostringstream number;
        number.imbue(out.getloc());
        number << std::setprecision(out.precision()) << operand.constant;
        return number.str();
    };

    for (const auto &instruction : operations)
    {
        using enum jit::FloatingSimdOperation;
        const char *opcode = "";
        const char *op = "";
        switch (instruction.operation)
        {
        case Copy:
            opcode = "COPY_F64";
            break;
        case Add:
            opcode = "ADD_F64";
            op = " + ";
            break;
        case Subtract:
            opcode = "SUBTRACT_F64";
            op = " - ";
            break;
        case Multiply:
            opcode = "MULTIPLY_F64";
            op = " * ";
            break;
        case Divide:
            opcode = "DIVIDE_F64";
            op = " / ";
            break;
        }
        out << "    slot[" << instruction.resultSlot << "] = " << opcode << ' ';
        printOperand(instruction.left);

        // ---------------------------------------------------------------
        // Copy reads one value. Arithmetic needs a left and right value.
        // ---------------------------------------------------------------
        auto expression = sourceOperand(instruction.left);
        if (instruction.operation != Copy)
        {
            out << ", ";
            printOperand(instruction.right);
            expression += op + sourceOperand(instruction.right);
        }
        out << "  # ";
        if (!instruction.destinationVarname.empty())
            out << instruction.destinationVarname << " = ";

        out << expression << '\n';
        sourceExpressions[instruction.resultSlot] = '(' + expression + ')';
    }

    const auto expressionToAdd = sourceOperand(valueToAdd);
    out << "    expression to add: " << expressionToAdd << '\n';
    out << "    add ";
    printOperand(valueToAdd);
    out << "  # " << loopDetails.accumulatorName << " = " << loopDetails.accumulatorName << " + " << expressionToAdd
        << '\n'
        << "    Add each valid lane directly to the running total in loop order to preserve rounding.\n"
        << "    scalar bytecode range [" << loopDetails.loopStartOffset << ", " << loopDetails.resumeOffset << ")\n";

    return out.str();
}

using DoubleSumVariables = std::unordered_map<std::string, FloatingSimdOperand>;

std::shared_ptr<const DoubleSumPlan> DoubleSumPlan::makeDoubleSumPlan(
    SumLoopDetails loopDetails,
    const std::unordered_map<std::string, Value> &initialVars,
    std::span<const std::unique_ptr<Stmt>> tempDeclarations,
    const Expr &expressionToAdd,
    ConvertToFloatingSimdOperand &toFloatingSumOperand)
{
    const auto &initialAccumulatorValue = initialVars.at(loopDetails.accumulatorName);

    DoubleSumVariables variables;
    for (const auto &[name, value] : initialVars)
    {
        // -------------------------------------------------------------------
        // The running `total` changes after every addition. Only the other
        // initial values can be used as constants for the expression to add.
        // -------------------------------------------------------------------
        if (name != loopDetails.accumulatorName)
            variables.emplace(
                name,
                FloatingSimdOperand{.constant = value.doubleValue, .isConstant = true, .isDouble = value.IS_DOUBLE});
    }
    variables.insert_or_assign(loopDetails.indexName, FloatingSimdOperand{.slot = 0});

    std::vector<jit::FloatingSimdInstruction> operations;
    unsigned tempSlotCount = 1; // Slot zero already holds the loop index.
    constexpr bool allowDivision = true;
    for (const auto &statement : tempDeclarations)
    {
        const auto &declaration = static_cast<const CreateVarStmt &>(*statement);
        const auto firstOperation = operations.size();
        const auto value =
            toFloatingSumOperand(declaration.value.get(), variables, operations, tempSlotCount, allowDivision);

        if (!value)
            return nullptr;

        variables.emplace(declaration.name, *value);

        if (operations.size() > firstOperation)
            operations.back().destinationVarname = declaration.name;
    }

    const auto valueToAdd = toFloatingSumOperand(&expressionToAdd, variables, operations, tempSlotCount, allowDivision);

    if (!valueToAdd)
        return nullptr;

    return std::make_shared<DoubleSumPlan>(DoubleSumPlan{
        std::move(loopDetails),
        initialAccumulatorValue.doubleValue,
        std::move(operations),
        *valueToAdd,
        tempSlotCount});
}
