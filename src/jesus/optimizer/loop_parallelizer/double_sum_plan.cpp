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
        << "    accumulator " << loopDetails.accumulatorName << " (" << scope << " slot " << loopDetails.accumulatorSlot
        << ") starts at " << initialAccumulatorValue << '\n'
        << "    expression to add: " << expressionToAddText << '\n';

    for (const auto &instruction : operations)
    {
        using enum jit::FloatingSimdOperation;
        const char *opcode = "";
        switch (instruction.operation)
        {
        case Copy:
            opcode = "COPY_F64";
            break;
        case Add:
            opcode = "ADD_F64";
            break;
        case Subtract:
            opcode = "SUBTRACT_F64";
            break;
        case Multiply:
            opcode = "MULTIPLY_F64";
            break;
        case Divide:
            opcode = "DIVIDE_F64";
            break;
        }
        out << "    slot[" << instruction.resultSlot << "] = " << opcode << ' ';
        printOperand(instruction.left);

        // ---------------------------------------------------------------
        // Copy reads one value. Arithmetic needs a left and right value.
        // ---------------------------------------------------------------
        if (instruction.operation != Copy)
        {
            out << ", ";
            printOperand(instruction.right);
        }
        out << '\n';
    }

    out << "    add ";
    printOperand(valueToAdd);
    out << " to " << loopDetails.accumulatorName << " in source order\n"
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
        expressionToAdd.toString(),
        std::move(operations),
        *valueToAdd,
        tempSlotCount});
}
