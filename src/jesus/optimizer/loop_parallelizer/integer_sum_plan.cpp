#include "integer_sum_plan.hpp"

#include <bit>
#include <optional>
#include <sstream>
#include <utility>

#include "ast/expr/binary_expr.hpp"
#include "ast/expr/grouping_expr.hpp"
#include "ast/expr/literal_expr.hpp"
#include "ast/expr/variable_expr.hpp"
#include "ast/stmt/create_var_stmt.hpp"

std::string IntegerSumPlan::describe() const
{
    const auto describeOperand = [](const IntegerSumOperand &operand) -> std::string
    {
        switch (operand.kind)
        {
        case IntegerSumOperand::Kind::Index:
            return "slot[0]";
        case IntegerSumOperand::Kind::Literal:
            return std::to_string(std::bit_cast<std::int32_t>(operand.value));
        case IntegerSumOperand::Kind::Temporary:
            return "slot[" + std::to_string(operand.value + 1) + ']';
        }
        return {};
    };

    const char *scope = loopDetails.scope == CountedSumScope::MethodLocals ? "local" : "global";

    std::ostringstream out;
    out << "    index " << loopDetails.indexName << " (" << scope << " slot " << loopDetails.indexSlot << ") starts at "
        << loopDetails.initialIndex << ", iterations=" << loopDetails.iterationCount << '\n'
        << "    AVX2 lanes per batch=" << laneCount << ", full batches=" << loopDetails.iterationCount / laneCount
        << ", valid lanes in final partial batch=" << loopDetails.iterationCount % laneCount << '\n'
        << "    accumulator " << loopDetails.accumulatorName << " (" << scope << " slot " << loopDetails.accumulatorSlot
        << ") starts at " << initialAcccumulatorValue << '\n';

    if (operations.size() <= SumLoopRegisters::temporaryCount)
    {
        out << "    Planned AVX2 register assignments:\n"
            << "      slot[0] -> ymm" << SumLoopRegisters::index << " # " << loopDetails.indexName << '\n';

        for (std::size_t slot = 0; slot < operations.size(); ++slot)
        {
            out << "      slot[" << slot + 1 << "] -> ymm" << SumLoopRegisters::firstTemporary + slot;
            if (!operations[slot].destinationVarname.empty())
                out << " # " << operations[slot].destinationVarname;

            out << '\n';
        }

        out << "      lane totals -> ymm" << SumLoopRegisters::total << " # " << loopDetails.accumulatorName << '\n';
    }

    std::vector<std::string> sourceExpressions;
    const auto sourceOperand = [&](const IntegerSumOperand &operand) -> std::string
    {
        if (!operand.sourceVarname.empty())
            return operand.sourceVarname;

        if (operand.kind == IntegerSumOperand::Kind::Temporary)
            return sourceExpressions[operand.value];

        if (operand.kind == IntegerSumOperand::Kind::Index)
            return loopDetails.indexName;

        return describeOperand(operand);
    };

    for (std::size_t operationIndex = 0; operationIndex < operations.size(); ++operationIndex)
    {
        const auto &operation = operations[operationIndex];
        const char *op = operation.op == IntegerSumOperation::Operator::Add        ? "+"
                         : operation.op == IntegerSumOperation::Operator::Subtract ? "-"
                                                                                   : "*";
        out << "    slot[" << operationIndex + 1 << "] = " << describeOperand(operation.left) << ' ' << op << ' '
            << describeOperand(operation.right) << "  # ";
        const auto expression = sourceOperand(operation.left) + ' ' + op + ' ' + sourceOperand(operation.right);
        if (!operation.destinationVarname.empty())
            out << operation.destinationVarname << " = ";
        out << expression << '\n';

        sourceExpressions.push_back('(' + expression + ')');
    }
    const auto expressionToAdd = sourceOperand(valueToAdd);
    out << "    expression to add: " << expressionToAdd << '\n';
    out << "    add " << describeOperand(valueToAdd) << "  # " << loopDetails.accumulatorName
        << " = " << loopDetails.accumulatorName << " + " << expressionToAdd << '\n'
        << "    Keep a running sum in each lane and skip unused lanes in the tail.\n"
        << "    Combine the lane sums and add the initial total with 32-bit wraparound.\n"
        << "    scalar bytecode range [" << loopDetails.loopStartOffset << ", " << loopDetails.resumeOffset << ")\n";

    return out.str();
}

namespace
{

using IntegerSumVariables = std::unordered_map<std::string, IntegerSumOperand>;

std::optional<IntegerSumOperand> toIntegerSumOperand(
    const Expr *expression, const IntegerSumVariables &variables, std::vector<IntegerSumOperation> &operations)
{
    // ----------------------------------
    // Removing parentheses: (((i))) -> i
    // ----------------------------------
    while (const auto *group = dynamic_cast<const GroupingExpr *>(expression))
        expression = group->expression.get();

    // -----------------------------------------------------------------
    // A literal like 5 in 3 * i + 5 is an integer lane constant.
    // -----------------------------------------------------------------
    if (const auto *literal = dynamic_cast<const LiteralExpr *>(expression))
    {
        if (!literal->value.IS_INT)
            return std::nullopt;

        return IntegerSumOperand{IntegerSumOperand::Kind::Literal, std::uint32_t(literal->value.intValue)};
    }

    // -----------
    // It's a var
    // -----------
    if (const auto *variable = dynamic_cast<const VariableExpr *>(expression))
    {
        const auto var = variables.find(variable->name);
        if (var == variables.end())
            return std::nullopt;

        auto operand = var->second;
        operand.sourceVarname = variable->name;
        return operand;
    }

    const auto *binary = dynamic_cast<const BinaryExpr *>(expression);
    // -----------------------------------------------------------------
    // The only remaining expressions allowed are binary arithmetic.
    // Calls, attributes and other expression types cannot become lanes.
    // -----------------------------------------------------------------
    if (!binary)
        return std::nullopt;

    using Operator = IntegerSumOperation::Operator;
    Operator op;
    switch (binary->op.type)
    {
    case TokenType::PLUS:
        op = Operator::Add;
        break;
    case TokenType::MINUS:
        op = Operator::Subtract;
        break;
    case TokenType::STAR:
        op = Operator::Multiply;
        break;
    default:
        return std::nullopt; // Jesus division returns a double.
    }

    const auto left = toIntegerSumOperand(binary->left.get(), variables, operations);
    const auto right = toIntegerSumOperand(binary->right.get(), variables, operations);

    if (!left || !right)
        return std::nullopt;

    const auto resultIndex = static_cast<std::uint32_t>(operations.size());
    operations.push_back({op, *left, *right});
    return IntegerSumOperand{IntegerSumOperand::Kind::Temporary, resultIndex};
}

} // namespace

std::shared_ptr<const IntegerSumPlan> makeIntegerSumPlan(
    SumLoopDetails loopDetails,
    const std::unordered_map<std::string, Value> &initialVariables,
    std::span<const std::unique_ptr<Stmt>> temporaryDeclarations,
    const Expr &expressionToAdd)
{
    const auto &initialAccumulatorValue = initialVariables.at(loopDetails.accumulatorName);

    // ----------------------------------------------------------
    // This plan describes 32-bit wrapping integer addition only.
    // ----------------------------------------------------------
    if (!initialAccumulatorValue.IS_INT)
        return nullptr;

    IntegerSumVariables variables;
    for (const auto &[name, value] : initialVariables)
    {
        // -------------------------------------------------------------
        // Only integer invariants can become lane constants. Exclude the
        // running total, whose value changes after every term.
        // -------------------------------------------------------------
        if (value.IS_INT && name != loopDetails.accumulatorName)
            variables.emplace(name, IntegerSumOperand{IntegerSumOperand::Kind::Literal, std::uint32_t(value.intValue)});
    }
    variables.insert_or_assign(loopDetails.indexName, IntegerSumOperand{IntegerSumOperand::Kind::Index});

    std::vector<IntegerSumOperation> operations;
    for (const auto &statement : temporaryDeclarations)
    {
        // Discovery already proved these are private declarations in order.
        const auto &declaration = static_cast<const CreateVarStmt &>(*statement);
        const auto firstOperation = operations.size();
        const auto intValue = toIntegerSumOperand(declaration.value.get(), variables, operations);

        if (!intValue)
            return nullptr;

        if (operations.size() > firstOperation)
            operations.back().destinationVarname = declaration.name;

        variables.emplace(declaration.name, *intValue);
    }

    const auto valueToAdd = toIntegerSumOperand(&expressionToAdd, variables, operations);

    // -----------------------------------------------------------------
    // Attach a plan only when every operation in the term uses integers.
    // -----------------------------------------------------------------
    if (!valueToAdd)
        return nullptr;

    return std::make_shared<IntegerSumPlan>(
        IntegerSumPlan{std::move(loopDetails), initialAccumulatorValue.intValue, std::move(operations), *valueToAdd});
}
