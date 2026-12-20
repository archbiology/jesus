#include "loop_parallelizer.hpp"
#include "loop_parallelizer/integer_sum_plan.hpp"
#include "loop_parallelizer/double_sum_plan.hpp"

#include <functional>
#include <algorithm>
#include <bit>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <optional>
#include <utility>
#include <unordered_map>
#include <unordered_set>

#include "ast/expr/grouping_expr.hpp"
#include "ast/expr/method_call_expr.hpp"
#include "interpreter/runtime/method.hpp"
#include "ast/expr/binary_expr.hpp"
#include "ast/expr/literal_expr.hpp"
#include "ast/expr/variable_expr.hpp"
#include "ast/stmt/create_class_stmt.hpp"
#include "ast/stmt/create_method_stmt.hpp"
#include "ast/stmt/create_var_stmt.hpp"
#include "ast/stmt/if_stmt.hpp"
#include "ast/stmt/print_stmt.hpp"
#include "ast/stmt/repeat_while_stmt.hpp"
#include "ast/stmt/return_stmt.hpp"
#include "ast/stmt/update_var_stmt.hpp"

std::string SimdLoopPlan::describe() const
{
    std::ostringstream out;
    constexpr unsigned avx2Lanes = jit::SimdLoopBodyPlan::avx2Lanes;

    // ------------------------------------------------------------------------------
    // Use a consistent number format regardless of the computer's regional settings.
    // For example, write 1234.56 instead of 1234,56 in locales that use commas.
    // ------------------------------------------------------------------------------
    out.imbue(std::locale::classic());

    out << "SIMD sum of double-precision calculations, integer result, outerLoop iterations="
        << simdLoopBody.iterationCount << ", inner iterations=" << iterationCount
        << ", AVX2 lanes per batch=" << avx2Lanes
        << ", recurrence iteration limit per lane=" << simdLoopBody.maxIterations
        << ", max counted steps across a full batch=" << std::uint64_t{simdLoopBody.maxIterations} * avx2Lanes
        << " (scalar instructions: " << loopStartOffset << ".." << resumeOffset - 1 << ")\n";

    // --------------------------------------------------------------------------
    // max_digits10 means the maximum number of significant decimal digits needed
    // to preserve a floating-point value when written and read back.
    // For a typical 64-bit double, this value is 17, not 10.
    // max_digits10 doesn't means 10. It would mean '17' in this case.
    // Thank C++ guys for this confusion.
    // --------------------------------------------------------------------------
    out << std::setprecision(std::numeric_limits<double>::max_digits10);

    const auto &body = simdLoopBody;
    const auto printSlot = [&](unsigned slot) { out << "slot[" << slot << ']'; };
    const auto printOperand = [&](const jit::FloatingSimdOperand &operand)
    {
        if (operand.isConstant)
            out << operand.constant;
        else
            printSlot(operand.slot);

        out << (operand.isDouble ? " (double)" : " (int)");
    };

    enum class Precedence
    {
        Additive,       // Lowest: + and -
        Multiplicative, // Higher: * and /
        Value           // Highest: variables, constants, temporary slots
    };

    struct ExpressionText
    {
        /**
         * @brief the readable expression, such as `price * 2`.
         */
        std::string text;
        Precedence precedence = Precedence::Value;
    };
    /**
     * @brief Stores the readable expression previously calculated for each temporary slot.
     */
    std::unordered_map<unsigned, ExpressionText> tempExprs;

    const auto toReadableExpression = [&](const jit::FloatingSimdOperand &operand) -> ExpressionText
    {
        if (!operand.sourceVarname.empty())
            return {operand.sourceVarname};

        if (operand.isConstant)
        {
            std::ostringstream number;
            number.imbue(out.getloc()); // format number output
            number << std::setprecision(out.precision()) << operand.constant;
            return {number.str()};
        }

        if (const auto found = tempExprs.find(operand.slot); found != tempExprs.end())
            return found->second;

        return {"slot[" + std::to_string(operand.slot) + ']'};
    };

    /**
     * @brief Print example: slot[12] = MULTIPLY_F64 2 (double), slot[8] (double)  # 2 * x
     */
    const auto printInstructions =
        [&](const char *indent, const char *blockName, const std::vector<jit::FloatingSimdInstruction> &instructions)
    {
        using enum jit::FloatingSimdOperation;

        tempExprs.clear();
        out << indent << blockName << ":\n";
        if (instructions.empty())
            out << indent << "  (none)\n";

        for (const auto &instruction : instructions)
        {
            // -----------------
            // Print: slot[12] =
            // -----------------
            out << indent << "  ";
            printSlot(instruction.resultSlot);
            out << " = ";

            // -------------------
            // Print: MULTIPLY_F64
            // -------------------
            const char *operatorSymbol = nullptr;
            auto precedence = Precedence::Additive;
            switch (instruction.operation)
            {
            case Copy:
                out << "COPY_F64 ";
                break;

            case Add:
                out << "ADD_F64 ";
                operatorSymbol = " + ";
                break;

            case Subtract:
                out << "SUBTRACT_F64 ";
                operatorSymbol = " - ";
                break;

            case Multiply:
                out << "MULTIPLY_F64 ";
                operatorSymbol = " * ";
                precedence = Precedence::Multiplicative;
                break;

            case Divide:
                out << "DIVIDE_F64 ";
                operatorSymbol = " / ";
                precedence = Precedence::Multiplicative;
                break;
            }

            // -----------------------------------
            // Print: 2 (double), slot[8] (double)
            // -----------------------------------
            printOperand(instruction.left);
            if (operatorSymbol)
            {
                out << ", ";
                printOperand(instruction.right);
            }

            // -------------------------------------
            // Convert the expression to text: 2 * x
            // -------------------------------------
            auto expression = toReadableExpression(instruction.left);
            if (operatorSymbol)
            {
                auto right = toReadableExpression(instruction.right);

                if (expression.precedence < precedence)
                    expression.text = '(' + expression.text + ')';

                if (right.precedence <= precedence)
                    right.text = '(' + right.text + ')';

                expression.text += operatorSymbol + right.text;
                expression.precedence = precedence;
            }

            // ----------------------------------------
            // Print the expression as comment: # 2 * x
            // ----------------------------------------
            if (!instruction.destinationVarname.empty())
            {
                out << "  # " << instruction.destinationVarname << " = " << expression.text;
                tempExprs.clear();
            }
            else
            {
                if (operatorSymbol)
                    out << "  # " << expression.text;

                tempExprs.insert_or_assign(instruction.resultSlot, std::move(expression));
            }
            out << '\n';
        }
    };

    // ---------------------------------------------------------
    // Print: Outer index: slot[0], start 0, count 1200  # y = 0
    // ---------------------------------------------------------
    out << "    Outer index: ";
    printSlot(body.outerIndexSlot);
    out << ", start " << body.initialIndexValue << ", count " << body.iterationCount;
    if (!outerIndexName.empty())
        out << "  # " << outerIndexName << " = " << body.initialIndexValue;

    // ---------------------------------------------------------
    // Print: Inner index: slot[1], start 0, count 1200  # x = 0
    // ---------------------------------------------------------
    out << "\n    Inner index: ";
    printSlot(body.innerIndexSlot);
    out << ", start " << firstLaneIndex << ", count " << iterationCount;
    if (!innerIndexName.empty())
        out << "  # " << innerIndexName << " = " << firstLaneIndex;

    const auto initialAccumulatorValue = std::bit_cast<std::int32_t>(body.initialAccumulatorValue);
    out << '\n'
        << "    SIMD plan slots: " << body.tempSlotCount << "  # Each slot holds four values.\n"
        << "    Accumulator: " << resultVariableName << " (local[" << resultVariableSlot << "]), initial "
        << initialAccumulatorValue << "  # " << resultVariableName << " = " << initialAccumulatorValue << '\n';

    // -----------------------------------------------------
    // Print which YMM registers are assigned to which slots
    // -----------------------------------------------------
    if (!body.registersAssignedToSlots.empty())
    {
        out << "    Planned AVX2 slot storage:\n";
        for (std::size_t slot = 0; slot < body.registersAssignedToSlots.size(); ++slot)
        {
            out << "      slot[" << slot << "] -> ";
            if (const auto reg = body.registersAssignedToSlots[slot])
                out << "ymm" << *reg;
            else
                out << "[rsp + " << slot * avx2Lanes * sizeof(double) << ']';
            out << '\n';
        }
    }

    // --------------------------------------------
    // Print the "IR" (Intermediate Representation)
    // --------------------------------------------
    printInstructions("    ", "innerLoop", body.innerLoop);

    // --------------------------------------------------------------
    // Print: Mandelbrot.mandelbrot: at most 1000 iterations per lane
    // --------------------------------------------------------------
    out << "    " << calledMethodName << ": at most " << body.maxIterations << " iterations per lane\n";
    printInstructions("        ", "opsBeforeInnerLoop (initialize method state)", body.opsBeforeInnerLoop);
    printInstructions("        ", "opsBeforeIfThenReturn (before the early-return check)", body.opsBeforeIfThenReturn);

    out << "        leftIfValue = ";
    printOperand(body.leftIfValue);
    out << "\n        rightIfValue = ";
    printOperand(body.rightIfValue);

    // -------------------------------------------------------------------
    // Print: returnWhenLeftValueIsGreater = true  # return if x2 + y2 > 4
    // -------------------------------------------------------------------
    out << "\n        returnWhenLeftValueIsGreater = " << (body.returnWhenLeftValueIsGreater ? "true" : "false")
        << "  # return if ";
    out << toReadableExpression(body.leftIfValue).text;
    out << (body.returnWhenLeftValueIsGreater ? " > " : " < ");
    out << toReadableExpression(body.rightIfValue).text;
    out << '\n';

    // --------------------------
    // Print opsAfterIfThenReturn
    // --------------------------
    printInstructions("        ", "opsAfterIfThenReturn (after the early-return check)", body.opsAfterIfThenReturn);

    out << "    Resume at scalar instruction " << resumeOffset << '\n';

    return out.str();
}

namespace
{

using namespace jit;
using MethodBody = std::vector<std::unique_ptr<Stmt>>;
using Constants = std::unordered_map<std::string, Value>;

template <typename T> const T *expressionAs(const Expr *expr)
{
    // -----------------------------------------------------------
    // Parentheses do not change the expression's type.
    // Skip them until the expression is no longer in parentheses.
    // These are all the same:
    //       a + b
    //      (a + b)
    //     ((a + b))
    // -----------------------------------------------------------
    while (const auto *group = dynamic_cast<const GroupingExpr *>(expr))
        expr = group->expression.get();

    // -------------------------------------
    // Return the requested type, or nullptr
    // -------------------------------------
    return dynamic_cast<const T *>(expr);
}

bool isSameVar(const Expr *expr, const std::string &name)
{
    const auto *variable = expressionAs<VariableExpr>(expr);
    return variable && variable->name == name;
}

const Value *getConstantValue(const Expr *expr, const Constants &variables)
{
    if (const auto *literal = expressionAs<LiteralExpr>(expr))
        return &literal->value;

    if (const auto *variable = expressionAs<VariableExpr>(expr))
    {
        const auto value = variables.find(variable->name);
        if (value != variables.end())
            return &value->second;
    }

    return nullptr;
}

struct Assignment
{
    const std::string &name;
    const Expr *value;

    /** @brief if false, it is a var update stmt */
    bool isVarCreation;
};

std::optional<Assignment> getAssignStmt(const Stmt &stmt)
{
    if (const auto *create = dynamic_cast<const CreateVarStmt *>(&stmt))
        return Assignment{create->name, create->value.get(), true};

    if (const auto *update = dynamic_cast<const UpdateVarStmt *>(&stmt))
        return Assignment{update->name, update->value.get(), false};

    return std::nullopt;
}

std::size_t readInitializerStmts(const MethodBody &body, Constants &constants, bool allowUpdates = false)
{
    /**
     * @brief next instruction after var initializations
     */
    std::size_t nextInstruction = 0;

    for (; nextInstruction < body.size(); nextInstruction++)
    {
        const auto assignment = getAssignStmt(*body[nextInstruction]);

        // -----------------------------------------------------
        // If the instruction is not 'create v = c' or 'v = c'
        // then we are 'after' initializations, and we can stop
        // -----------------------------------------------------
        const bool isVariableUpdate = assignment && !assignment->isVarCreation;
        const bool invalidVarUpdate = isVariableUpdate && !allowUpdates;
        if (!assignment || invalidVarUpdate)
            break;

        // -------------------------------------------------------------------------------------
        // Track the last literal assigned before the loop, e.g. create i = 0 followed by i = 3.
        // -------------------------------------------------------------------------------------
        const bool alreadyDeclared = constants.contains(assignment->name);
        const bool redeclaresVariable = assignment->isVarCreation && alreadyDeclared;
        const bool updatesUndeclaredVariable = !assignment->isVarCreation && !alreadyDeclared;

        if (redeclaresVariable || updatesUndeclaredVariable)
            break;

        // --------------------------------------------------
        // If the initial values are not literals, we can't
        // deterministically know the iterations. Let's stop.
        // --------------------------------------------------
        const auto *literal = expressionAs<LiteralExpr>(assignment->value);
        if (!literal || !literal->value.IS_NUMBER)
            break;

        constants.insert_or_assign(assignment->name, literal->value);
    }

    return nextInstruction;
}

} // namespace

struct CountedLoop
{
    /**
     * @brief `i` in `repeat while i < n:`
     */
    std::string indexVar;

    /**
     * @brief `n` in `repeat while i < n`
     */
    const Expr *loopLimit;

    /**
     * @brief Consider `i = indexInitialValue; repeat while i < stopValue: ...`
     */
    int indexInitialValue, stopValue;

    using Scope = CountedSumScope;

    struct Accumulation
    {
        Scope scope;
        std::string accumulatorName;
        const Expr *rightExpr; // In total = total + i * i, this points to i * i in the loop body.
    };

    // -----------------------------------------------------------
    // A counted loop advances by one until indexVar >= stopValue.
    // -----------------------------------------------------------
    std::optional<Accumulation> accumulation = std::nullopt;

    std::uint32_t iterationsCount() const
    {
        return indexInitialValue < stopValue ? static_cast<std::uint32_t>(std::int64_t{stopValue} - indexInitialValue)
                                             : 0;
    }
};

namespace
{

/**
 * @brief Find the values the loop index will use.
 *
 * For example, if i starts at 3, then `repeat while i < 6` with
 * `i = i + 1` visits 3, 4 and 5.
 */
std::optional<CountedLoop> convertToCountedLoop(const RepeatWhileStmt &loop, const Constants &variables)
{
    // -----------------------------------------------------------------
    // The loop condition must have the form: index < limit.
    // Other comparisons, such as <=, > and >=, are not supported.
    // The loop must also have a body containing at least one statement.
    // -----------------------------------------------------------------
    const auto *condition = expressionAs<BinaryExpr>(loop.condition.get());
    if (!condition || condition->op.type != TokenType::LESS || loop.body.empty())
        return std::nullopt;

    // ---------------------------------------------------------
    // The left side of the condition identifies the loop index.
    // It must be a variable, not a calculated expression.
    // ---------------------------------------------------------
    const auto *indexVar = expressionAs<VariableExpr>(condition->left.get());
    if (!indexVar)
        return std::nullopt;

    // -----------------------------------------------------------------------
    // Both the initial index value and the loop limit must be known integers.
    // This allows the compiler to calculate the number of loop iterations
    // before generating the SIMD instructions.
    // -----------------------------------------------------------------------
    const auto *leftValue = getConstantValue(condition->left.get(), variables);
    const auto *rightValue = getConstantValue(condition->right.get(), variables);
    if (!leftValue || !leftValue->IS_INT || !rightValue || !rightValue->IS_INT)
        return std::nullopt;

    // ----------------------------------------------
    // The last statement must update the loop index.
    // For example: i = i + 1.
    // ----------------------------------------------
    const auto varUpdate = getAssignStmt(*loop.body.back());
    if (!varUpdate || varUpdate->isVarCreation || varUpdate->name != indexVar->name)
        return std::nullopt;

    // ------------------------------------------------------------------
    // The update must add a value to the current index:
    // i = i + value.
    // Assignments such as i = i - 1 or i = anotherVar are not supported.
    // ------------------------------------------------------------------
    const auto *increment = varUpdate ? expressionAs<BinaryExpr>(varUpdate->value) : nullptr;
    if (!increment || increment->op.type != TokenType::PLUS || !isSameVar(increment->left.get(), indexVar->name))
        return std::nullopt;

    // --------------------------------------------------------------
    // Every iteration must advance the index by exactly one.
    // This guarantees consecutive indexes with no gaps between them.
    // For example: i = i + 1.
    //
    // TODO: address the following
    //  i = i + 1       // Accepted
    //  i = i + step    // Rejected, even if step is known to be 1
    //  i = 1 + i       // Rejected
    // --------------------------------------------------------------
    constexpr int unitStep = 1;
    const auto *unit = increment ? expressionAs<LiteralExpr>(increment->right.get()) : nullptr;
    if (!unit || !unit->value.IS_INT || unit->value.intValue != unitStep)
        return std::nullopt;

    // --------------------------------------------
    // The loop index cannot also be its own limit.
    // For example: repeat while i < i.
    // --------------------------------------------
    if (isSameVar(condition->right.get(), indexVar->name))
        return std::nullopt;

    return CountedLoop{indexVar->name, condition->right.get(), leftValue->intValue, rightValue->intValue};
}

/**
 * @brief Find the total and the expression after + in one assignment.
 *
 * For `total = total + i * i`, return the name `total` and the expression `i * i`.
 */
std::optional<Assignment> getLoopAccumulation(const Stmt &statement, const Constants &values, const CountedLoop &loop)
{
    const auto total = getAssignStmt(statement);

    // --------------------------------------------------
    // The total must be updated, not declared, and must
    // have an initial value before the loop starts.
    // --------------------------------------------------
    if (!total || total->isVarCreation || !values.contains(total->name))
        return std::nullopt;

    // -------------------------------------------------------------------
    // The accumulator/total cannot also be the loop index or its limit.
    // The loop index is updated by the counted-loop logic, and
    // changing the limit would invalidate the calculated iteration count.
    // -------------------------------------------------------------------
    if (total->name == loop.indexVar || isSameVar(loop.loopLimit, total->name))
        return std::nullopt;

    // -------------------------------------------
    // Accept only: total = total + value
    // Example: total = total + mandelbrot(cx, cy)
    // -------------------------------------------
    const auto *addition = expressionAs<BinaryExpr>(total->value);
    if (!addition || addition->op.type != TokenType::PLUS || !isSameVar(addition->left.get(), total->name))
        return std::nullopt;

    constexpr auto isCreation = false;
    return Assignment{total->name, addition->right.get(), isCreation};
}

std::optional<FloatingSimdOperand> convertExpressionToFloatingSimd(
    const Expr *expr,
    const std::unordered_map<std::string, FloatingSimdOperand> &simdVars,
    std::vector<FloatingSimdInstruction> &simdLoop,
    unsigned &tempSlotCount,
    bool allowDivision);

/**
 * @brief Analyze a repeat-while loop and attach a CountedLoop plan when it qualifies.
 *
 * Recognizes loops that accumulate values calculated independently of
 * previous iterations, such as:
 *
 * @code
 * create total = 7
 * create i = 3
 *
 * repeat while i < 6:
 *     total = total + i * i
 *     i = i + 1
 * amen
 * @endcode
 *
 * Here, `i * i` can be calculated independently for each iteration:
 * 3 * 3, 4 * 4 and 5 * 5.
 *
 * An expression such as `total * i` is rejected because it depends
 * on the value of `total` from the previous iteration.
 *
 * If the loop qualifies, its CountedLoop plan is attached to the
 * RepeatWhileStmt through `loop->countedLoop`. Otherwise, the loop
 * remains unchanged.
 *
 * This function recognizes counted sums and plans integer sums. It does not generate SIMD
 * instructions. SimdLoopPlanner::plan() handles nested loops that
 * accumulate results from method calls and can be executed using SIMD.
 */
void extractCountedSum(const MethodBody &body, CountedLoop::Scope scope)
{
    Constants initialVars;
    constexpr bool allowUpdates = true;
    const auto nextInstruction = readInitializerStmts(body, initialVars, allowUpdates);

    // ----------------------------
    // If there is no loop, return
    // ----------------------------
    const bool noLoop = nextInstruction == body.size();
    if (noLoop)
        return;

    // -------------------------------------------------------------------------------
    // The last two statements must update the total and advance the index, in that order.
    // For example, total = total + i * i must use i before i = i + 1 changes it.
    // -------------------------------------------------------------------------------
    constexpr std::size_t lastStatements = 2;
    auto *loop = dynamic_cast<RepeatWhileStmt *>(body[nextInstruction].get());
    const bool hasRoomForSumAndIncrement = loop && loop->body.size() >= lastStatements;
    if (!hasRoomForSumAndIncrement)
        return;

    // -----------------------------------------------------------------------
    // We need to know which index each iteration uses. For example,
    // if i starts at 3 and increases by one, the first values are 3, 4, 5, 6.
    // -----------------------------------------------------------------------
    auto countedLoop = convertToCountedLoop(*loop, initialVars);
    if (!countedLoop)
        return;

    // ----------------------------------------------------------
    // In `total = total + value`, let's extract `total`, if any.
    // ----------------------------------------------------------
    const auto tempVarDeclarationsInLoop = loop->body.size() - lastStatements;
    const auto total = getLoopAccumulation(*loop->body[tempVarDeclarationsInLoop], initialVars, *countedLoop);
    if (!total)
        return;

    // ------------------------------------------------------
    // Check if we are inside a method or outside (top level)
    // ------------------------------------------------------
    const bool insideMethod = scope == CountedLoop::Scope::MethodLocals;
    const bool loopDeclaresTempVars = tempVarDeclarationsInLoop != 0;
    if (insideMethod)
    {
        // ---------------------------------------------------------------------
        // Only the returned total escapes the method.
        // Variables declared inside the loop are private to the method.
        // Require the loop and its return to be the last two statements.
        // An extra statement could change the result before the method returns.
        // ---------------------------------------------------------------------
        const auto *result = dynamic_cast<const ReturnStmt *>(body.back().get());
        constexpr std::size_t loopAndReturn = 2;
        const bool onlyOneStatementAfterLoop = nextInstruction + loopAndReturn == body.size();
        const bool returnsTotal = result && isSameVar(result->value.get(), total->name);

        if (!onlyOneStatementAfterLoop || !returnsTotal)
            return;
    }
    else if (loopDeclaresTempVars)
    {
        // ---------------------------------------------------------------------
        // The optimized loop preserves only `total` and the loop index `i`.
        // A temporary variable declared inside the loop may still be read
        // by later top-level statements. The counted-loop representation
        // does not preserve these other variables, so we cannot optimize
        // this loop without changing the program's behavior.
        //
        // Example:
        //  create total = 7
        //  create i = 3
        //
        //  repeat while i < 6:
        //     create square = i * i  // <--- HERE we have a temp var.
        //     total = total + square
        //     i = i + 1
        //  amen
        //
        //  say total
        //  say square // FIXME: this should not be allowed; square should be out of scope here.
        //
        // In the code above, `square` is a temp var that is not preserved
        // in a our current counted loop.
        // ---------------------------------------------------------------------
        return;
    }

    // ---------------------------------------------------------------------
    // Check that the expression added to `total` can be calculated without
    // knowing the result of the previous iteration.
    //
    // It may use:
    // - The loop index, which has a known value in each iteration.
    // - Variables initialized before the loop, whose values do not change.
    // - Temporary variables calculated earlier in the same iteration.
    //
    // It must not read `total`, directly or through another expression,
    // because each new value of `total` depends on the previous iteration.
    // ---------------------------------------------------------------------
    std::unordered_set<std::string> tempVarsCreatedInLoop;
    const std::function<bool(const Expr *)> isIndependentOfPreviousIterations = [&](const Expr *expr)
    {
        // ---------------------------------------------------------
        // A number such as 5 has the same value in every iteration.
        // Other literal types could change the meaning of +.
        // ---------------------------------------------------------
        if (const auto *literal = expressionAs<LiteralExpr>(expr))
            return literal->value.IS_NUMBER;

        // ---------------------------------------------------------------
        // In total = total + i, each iteration knows its own i.
        // In total = total + total * i, computing total * i requires
        // the previous iteration's result. We also reject unknown
        // variables because we cannot tell where their values come from.
        // ---------------------------------------------------------------
        if (const auto *variable = expressionAs<VariableExpr>(expr))
        {
            const bool readsRunningTotal = variable->name == total->name;
            const bool declaredBeforeLoop = initialVars.contains(variable->name);
            const bool computedThisIteration = tempVarsCreatedInLoop.contains(variable->name);

            return !readsRunningTotal && (declaredBeforeLoop || computedThisIteration);
        }

        // --------------------------------------------------------------
        // Calls and other expressions may have side effects.
        // For example, a call could change a global during the loop.
        // Let's make sure it's a binary expression (not print, not call)
        // --------------------------------------------------------------
        const auto *binary = expressionAs<BinaryExpr>(expr);
        if (!binary)
            return false;

        // ----------------------------------------------------------------
        // Make sure it's an aritmethic operation, and not division by zero
        // ----------------------------------------------------------------
        const auto op = binary->op.type;
        const bool isDivision = op == TokenType::SLASH;
        const bool isAdditionSubtractionOrMultiplication =
            op == TokenType::PLUS || op == TokenType::MINUS || op == TokenType::STAR;

        if (isDivision)
        {
            // ---------------------------------------------------------------------
            // Division by zero throws. Only accept a divisor known to stay nonzero.
            // The initial value of i can be misleading. If i starts at -1,
            // the next iteration of 10 / i would divide by zero.
            // ---------------------------------------------------------------------
            const auto *divisor = getConstantValue(binary->right.get(), initialVars);
            const bool hasKnownNonzeroValue = divisor && divisor->IS_NUMBER && divisor->toNumber() != 0;
            const bool divisorIsLoopIndex = isSameVar(binary->right.get(), countedLoop->indexVar);

            if (!hasKnownNonzeroValue || divisorIsLoopIndex)
                return false;
        }
        else if (!isAdditionSubtractionOrMultiplication)
        {
            // ---------------------------------------------------------------------
            // Only addition, subtraction, multiplication and division are supported
            // by this analysis. Other operators may produce values that cannot be
            // used in a numeric sum. For example, comparisons produce booleans.
            // ---------------------------------------------------------------------
            return false;
        }

        // --------------------------------------
        // Check the binary operation recursively
        // --------------------------------------
        return isIndependentOfPreviousIterations(binary->left.get()) &&
               isIndependentOfPreviousIterations(binary->right.get());
    };

    // --------------------------------------------------------------------------
    // Every variable declared inside the loop must be calculated independently
    // of previous iterations. This allows the loop to calculate its value again
    // for each iteration without depending on values produced by earlier ones.
    //
    // A declaration must not reuse a name already declared before the loop
    // or earlier inside the loop. FIXME: This should have been rejected at parse time.
    //
    // For example, reject:
    //   create square = 10
    //   repeat while i < 6:
    //       create square = i * i
    //       ...
    //   amen
    //
    // The loop declaration cannot reuse the existing `square` variable.
    // --------------------------------------------------------------------------
    for (std::size_t i = 0; i < tempVarDeclarationsInLoop; ++i)
    {
        // ---------------------------------------------------------
        // Make sure all declarations of temp vars in the loop come
        // before calculating the `total = total + ...`
        // ---------------------------------------------------------
        const auto assignment = getAssignStmt(*loop->body[i]);
        const bool declaresVariable = assignment && assignment->isVarCreation;
        if (!declaresVariable)
            return;

        // FIXME: This should have been detected at parse time
        const bool redeclaresExistingVar =
            initialVars.contains(assignment->name) || tempVarsCreatedInLoop.contains(assignment->name);
        if (redeclaresExistingVar || !isIndependentOfPreviousIterations(assignment->value))
            return;

        tempVarsCreatedInLoop.insert(assignment->name);
    }

    // ----------------------------------
    // Safe:   total = total + i * i
    // Unsafe: total = total + total * i
    // ----------------------------------
    if (!isIndependentOfPreviousIterations(total->value))
        return;

    countedLoop->accumulation = CountedLoop::Accumulation{scope, total->name, total->value};
    SumLoopDetails loopDetails{
        .scope = scope,
        .indexName = countedLoop->indexVar,
        .accumulatorName = total->name,
        .initialIndex = countedLoop->indexInitialValue,
        .iterationCount = countedLoop->iterationsCount(),
    };
    // Select the first tempVarDeclarationsInLoop items from loop->body.
    const auto tempDeclarations = std::span(loop->body).first(tempVarDeclarationsInLoop);

    // ------------------------------------------------------------------------
    // Check the initial value of the accumulator to determine its numeric type.
    // Create a double sum plan for double accumulators, or an integer sum plan
    // for integer accumulators.
    // ------------------------------------------------------------------------
    if (initialVars.at(total->name).IS_DOUBLE)
        loop->doubleSumPlan = DoubleSumPlan::makeDoubleSumPlan(
            std::move(loopDetails), initialVars, tempDeclarations, *total->value, convertExpressionToFloatingSimd);
    else
        loop->integerSumPlan = makeIntegerSumPlan(std::move(loopDetails), initialVars, tempDeclarations, *total->value);

    loop->countedLoop = std::make_shared<CountedLoop>(std::move(*countedLoop));
}

FloatingSimdOperand toSimdNumber(const Value &value)
{
    return {.constant = value.doubleValue, .isConstant = true, .isDouble = value.IS_DOUBLE};
}

/**
 * @brief Limit each SIMD plan to 128 temporary storage slots.
 *
 * A slot is a position used by the compiler to store a value during
 * SIMD calculations. It is NOT a CPU register such as ymm0.
 * The compiler later decides how these values are placed in actual
 * CPU registers or other storage when generating machine code.
 *
 * Each slot represents one AVX vector containing four double-precision
 * numbers. Each number occupies 8 bytes, so one slot represents 32 bytes.
 *       4 doubles × 8 bytes (64 bits) = 32 bytes = one 256-bit AVX vector
 *
 * The limit of 128 slots therefore represents at most 4,096 bytes (4 KiB)
 * of SIMD values:
 *       128 slots * 4 numbers * 8 bytes = 4,096 bytes
 *
 * The value 128 is an implementation limit, not an AVX2 hardware restriction.
 * A larger value, such as 142, is also possible, but would allow larger
 * SIMD plans to be generated. Plans exceeding this limit are left to
 * ordinary execution instead of being converted to SIMD.
 */
constexpr unsigned maxTemporarySlots = 128;

using FloatingVariables = std::unordered_map<std::string, FloatingSimdOperand>;

std::optional<FloatingSimdOperand> convertExpressionToFloatingSimd(
    const Expr *expr,
    const FloatingVariables &simdVars,
    std::vector<FloatingSimdInstruction> &simdLoop,
    unsigned &tempSlotCount,
    bool allowDivision)
{
    //  -------------------------------------------------------------------------
    // A numeric literal can be used directly without generating an instruction.
    //  -------------------------------------------------------------------------
    if (const auto *literal = expressionAs<LiteralExpr>(expr); literal && literal->value.IS_NUMBER)
        return toSimdNumber(literal->value);

    // --------------------------------------------------------------------------------
    // A variable can be used only if it already has a value in the SIMD variables map.
    // Its operand tells us whether that value is a constant or stored in a SIMD slot.
    // --------------------------------------------------------------------------------
    if (const auto *variable = expressionAs<VariableExpr>(expr))
    {
        const auto value = simdVars.find(variable->name);
        if (value == simdVars.end())
            return std::nullopt;

        // Save the name to print on --print-ir
        auto operand = value->second;
        operand.sourceVarname = variable->name;

        return operand;
    }

    // -------------------------------------------------------------------------------
    // Only binary arithmetic expressions are supported beyond literals and variables.
    // Other expressions cannot be converted here.
    // -------------------------------------------------------------------------------
    const auto *binary = expressionAs<BinaryExpr>(expr);
    if (!binary)
        return std::nullopt;

    FloatingSimdOperation operation;
    switch (binary->op.type)
    {
    case TokenType::PLUS:
        operation = FloatingSimdOperation::Add;
        break;
    case TokenType::MINUS:
        operation = FloatingSimdOperation::Subtract;
        break;
    case TokenType::STAR:
        operation = FloatingSimdOperation::Multiply;
        break;
    case TokenType::SLASH:
        operation = FloatingSimdOperation::Divide;
        break;
    default:
        // ----------------------------------------------------------------------
        // Operators other than the four supported arithmetic operations
        // cannot be represented by the current floating-point SIMD instructions.
        // ----------------------------------------------------------------------
        return std::nullopt;
    }

    // -----------------------------------------------------------------------
    // Convert both operands before generating the instruction.
    // If either expression is unsupported, or there is no slot for the result,
    // the complete arithmetic expression cannot be converted.
    // -----------------------------------------------------------------------
    const auto left =
        convertExpressionToFloatingSimd(binary->left.get(), simdVars, simdLoop, tempSlotCount, allowDivision);
    const auto right =
        convertExpressionToFloatingSimd(binary->right.get(), simdVars, simdLoop, tempSlotCount, allowDivision);
    if (!left || !right || tempSlotCount >= maxTemporarySlots)
        return std::nullopt;

    if (operation == FloatingSimdOperation::Divide)
    {
        if (!allowDivision || !right->isConstant || right->constant == 0.0)
            return std::nullopt;
    }
    // ---------------------------------------------------------------------------
    // If both operands are integers, their original operation would use
    // integer arithmetic, which can overflow before conversion to floating point.
    // SIMD floating-point arithmetic would produce a different result.
    // ---------------------------------------------------------------------------
    else if (!left->isDouble && !right->isDouble)
        return std::nullopt;

    // -----------------------------------------------------------------------
    // Store the result in a new slot and return an operand that refers to it.
    // -----------------------------------------------------------------------
    const auto destination = tempSlotCount++;
    simdLoop.push_back({*left, *right, operation, destination});

    return FloatingSimdOperand{.slot = destination, .isDouble = true};
}

// ----------------------------------------------------------------------
// Track temporary SIMD values separately from VM variable slots.
// Variables that are updated on each loop iteration must keep the same
// storage slot, so their values can be read again on the next iteration.
// ----------------------------------------------------------------------
bool convertAssignmentToSimd(
    const Assignment &assignment,
    FloatingVariables &simdVars,
    const std::unordered_map<std::string, unsigned int> &persistentVarSlots,
    std::vector<FloatingSimdInstruction> &simdLoop,
    unsigned int &tempSlotCount,
    bool allowDivision)
{
    // ----------------------------------------------------------------------
    // A declaration must introduce a new SIMD variable.
    // An update must refer to a variable that already has a VM storage slot.
    // Reject declarations that reuse a name and updates to variables outside
    // the persistentVarSlots being tracked by this conversion.
    // ----------------------------------------------------------------------
    if (assignment.isVarCreation ? simdVars.contains(assignment.name) : !persistentVarSlots.contains(assignment.name))
        return false;

    const auto firstOperation = simdLoop.size();
    const auto value =
        convertExpressionToFloatingSimd(assignment.value, simdVars, simdLoop, tempSlotCount, allowDivision);

    // ---------------------------------------------------
    // The expression must produce a floating-point value.
    // ---------------------------------------------------
    if (!value || !value->isDouble)
        return false;

    if (assignment.isVarCreation)
    {
        // ------------------------------------------------------------------
        // If the declaration only reads an existing value, that value may
        // change during the next loop iteration. Copy it into a new SIMD slot
        // so this variable keeps the value it had when it was declared.
        // ------------------------------------------------------------------
        if (!value->isConstant && firstOperation == simdLoop.size() && tempSlotCount < maxTemporarySlots)
        {
            simdLoop.push_back(FloatingSimdInstruction::Copy(tempSlotCount, *value));
            simdVars.emplace(assignment.name, FloatingSimdOperand{.slot = tempSlotCount++, .isDouble = true});
        }
        //  ------------------------------------------------------
        // The value needs a copy, but no SIMD slot is available.
        //  ------------------------------------------------------
        else if (!value->isConstant && firstOperation == simdLoop.size())
            return false;

        // -----------------------------------------------------------------
        // A constant or a value calculated by new SIMD instructions can be
        // referenced directly; no additional copy is needed.
        // -----------------------------------------------------------------
        else
            simdVars.emplace(assignment.name, *value);

        // Save the name to print on --print-ir
        if (simdLoop.size() > firstOperation)
            simdLoop.back().destinationVarname = assignment.name;

        return true;
    }

    const auto destination = persistentVarSlots.at(assignment.name);

    // ------------------------------------------------------------------
    // The expression generated one or more instructions. Make its final
    // instruction write directly to the variable's existing persistentVarSlots slot.
    // This avoids keeping an extra temporary result slot.
    // ------------------------------------------------------------------
    if (simdLoop.size() > firstOperation)
    {
        simdLoop.back().resultSlot = destination;
        --tempSlotCount;
    }
    // ------------------------------------------------------------------
    // The expression produced an existing value or constant without
    // generating an instruction. Copy it into the variable's persistentVarSlots slot.
    // ------------------------------------------------------------------
    else
        simdLoop.push_back(FloatingSimdInstruction::Copy(destination, *value));

    simdLoop.back().destinationVarname = assignment.name;

    return true;
}

class SimdLoopPlanner
{
public:
    SimdLoopPlanner(const CreateClassStmt &klass, const MethodBody &body) : klass(klass), body(body)
    {
    }

    void plan();

private:
    void readInitializers();
    bool validateOnlyTwoStatementsRemain() const;
    bool findOuterLoop();
    bool convertOuterLoopToCountedLoop();

    bool planSimdNestedLoop();
    bool validateOuterLoopHasThreeStatements() const;
    bool readInnerLoopInitializer();
    bool findInnerLoop();
    void convertInnerLoopToCountedLoop();
    bool validateInnerLoopIndex() const;
    bool findAccumulatorUpdate();
    bool validateAccumulator() const;
    bool validateFinalResultStatement() const;
    void findCalledMethod();
    bool validateMethodCall() const;
    void initializeSimdPlan();
    bool convertInnerLoopDeclarations();
    bool convertMethodArguments();
    void storeOuterLoopInformation();
    void storeInitialAccumulatorValue();
    void assignSimdRegisters();
    void attachSimdLoopPlan();

    bool planMethodSimdLoop();
    void readMethodInitializers();
    bool validateMethodStructure() const;
    void findMethodLoop();
    void convertMethodLoopToCountedLoop();
    bool validateMethodLoop() const;
    bool associateMethodArguments();
    bool allocatePersistentVarSlots();
    bool convertCalculationsBeforeIfThenReturn();
    bool convertIfThenReturnCondition();
    bool convertCalculationsAfterIfThenReturn();
    bool validateIfThenReturnWasFound() const;
    bool convertMethodCalculations();
    bool convertEarlyReturnCondition(const IfStmt *exit);

    const CreateClassStmt &klass;
    const MethodBody &body;
    Constants initialVars;
    std::size_t nextInstruction = 0;
    RepeatWhileStmt *outerLoop = nullptr;
    std::optional<CountedLoop> outerCountedLoop;
    Constants innerValues;
    std::optional<Assignment> innerInitializer;
    const RepeatWhileStmt *innerLoop = nullptr;
    std::optional<CountedLoop> innerCountedLoop;
    // The accumulation and the index increment are the last two statements.
    static constexpr std::size_t innerTailStatements = 2;
    std::optional<Assignment> total;
    const MethodCallExpr *call = nullptr;
    std::shared_ptr<Method> method;
    SimdLoopBodyPlan simdLoopBody{};
    FloatingVariables simdVars;
    static constexpr auto allowDivision = true;
    std::vector<FloatingSimdOperand> simdArgs;

    Constants initial;
    const RepeatWhileStmt *loop = nullptr;
    std::optional<CountedLoop> countedLoop;
    std::unordered_map<std::string, unsigned> persistentVarSlots;
    std::vector<FloatingSimdInstruction> *section = nullptr;
    std::size_t calculationIndex = 0;
};

/**
 * @brief Plan SIMD execution when a method uses two nested loops to add up
 * the results of independent method calls to another method.
 *
 * @code
 * create total = 11
 * create row = 0
 * repeat while row < 9:
 *     create col = 0
 *     repeat while col < 7:
 *         create factor = 0.25 + col * 2.0 / 7
 *         create bias = 0.125 + row * 3.0 / 9
 *         total = total + my countSteps factor, bias
 *         col = col + 1
 *     amen
 *     row = row + 1
 * amen
 * return total
 * @endcode
 *
 * extractCountedSum() can check arithmetic such as `total = total + i * i` without method calls.
 */
void SimdLoopPlanner::plan()
{
    readInitializers();

    if (!validateOnlyTwoStatementsRemain())
        return;

    if (!findOuterLoop())
        return;

    if (!convertOuterLoopToCountedLoop())
        return;

    planSimdNestedLoop();
}

void SimdLoopPlanner::readInitializers()
{
    nextInstruction = readInitializerStmts(body, initialVars);
}

bool SimdLoopPlanner::validateOnlyTwoStatementsRemain() const
{
    // -----------------------------------------------------------------------
    // Supported method structure:
    //
    //     create total = 0
    //     create rows = 100
    //
    //     # Initializatinos finished
    //
    //  1: repeat while i < rows:
    //         ...
    //     amen
    //
    //  2: return total
    //
    // Initializers must come first, followed by exactly one outer loop
    // and one final statement that uses the loop's result.
    //
    // Methods without a loop or without a final statement are not candidates
    // for this SIMD parallelization.
    // -----------------------------------------------------------------------
    constexpr std::size_t simdLoopBodyStatements = 2;
    const auto emptyBody = nextInstruction == body.size();
    return !emptyBody && nextInstruction + simdLoopBodyStatements == body.size();
}

bool SimdLoopPlanner::findOuterLoop()
{
    // ------------------------------------------------------------------------
    // The first statement after the initializers must be the outer loop.
    // It must follow the counted-loop structure supported by the SIMD planner.
    // ------------------------------------------------------------------------
    outerLoop = dynamic_cast<RepeatWhileStmt *>(body[nextInstruction].get());
    return outerLoop != nullptr;
}

bool SimdLoopPlanner::convertOuterLoopToCountedLoop()
{
    outerCountedLoop = convertToCountedLoop(*outerLoop, initialVars);
    return outerCountedLoop.has_value();
}

bool SimdLoopPlanner::planSimdNestedLoop()
{
    if (!validateOuterLoopHasThreeStatements())
        return false;

    if (!readInnerLoopInitializer())
        return false;

    if (!findInnerLoop())
        return false;

    convertInnerLoopToCountedLoop();
    if (!validateInnerLoopIndex())
        return false;

    if (!findAccumulatorUpdate())
        return false;

    if (!validateAccumulator())
        return false;

    if (!validateFinalResultStatement())
        return false;

    findCalledMethod();
    if (!validateMethodCall())
        return false;

    initializeSimdPlan();
    if (!convertInnerLoopDeclarations())
        return false;

    if (!convertMethodArguments())
        return false;

    // ---------------------------------------------------------------
    // The called method must match the supported repeated-calculation
    // pattern, including its counted loop and optional early return.
    // ---------------------------------------------------------------
    if (!planMethodSimdLoop())
        return false;

    storeOuterLoopInformation();
    storeInitialAccumulatorValue();
    assignSimdRegisters();
    attachSimdLoopPlan();

    return true;
}

bool SimdLoopPlanner::validateOuterLoopHasThreeStatements() const
{
    // --------------------------------------------------
    // Supported structure:
    //
    //     create total = 0
    //     create i = 0
    //
    //     repeat while i < rows:
    //         create j = 0
    //
    //         repeat while j < columns:
    //             create x = ...
    //             create y = ...
    //             total = total + self.calculate(x, y)
    //             j = j + 1
    //         amen
    //
    //         i = i + 1
    //     amen
    //
    //     return total
    // --------------------------------------------------
    // The outer loop must have exactly three statements:
    //
    //  1:  create j = 0
    //  2:  repeat while j < columns:
    //        total = total + func(a,b)
    //        j = j + 1
    //     amen
    //  3: i = i + 1
    //
    // The first statement initializes the inner loop index, the second
    // is the inner loop, and the third advances the outer loop index.
    // Additional statements are not supported because this plan only
    // translates these three parts into SIMD calculations.
    // --------------------------------------------------
    return outerLoop->body.size() == 3;
}

bool SimdLoopPlanner::readInnerLoopInitializer()
{
    innerValues = initialVars;

    // ---------------------------------------------------------------
    // The inner loop index must be initialized inside the outer loop.
    // This resets it on every outer-loop iteration (j=0).
    //
    // For example, j must be initialized to 0 each time a new row
    // is processed, rather than continuing from the previous row.
    //
    // readInitializerStmts returns 1 only when the first statement
    // is a supported literal initializer.
    // ---------------------------------------------------------------
    if (readInitializerStmts(outerLoop->body, innerValues) != 1)
        return false;

    if (const auto assignment = getAssignStmt(*outerLoop->body[0]))
        innerInitializer.emplace(*assignment);

    return true;
}

bool SimdLoopPlanner::findInnerLoop()
{
    // ---------------------------------------------------------------
    // The second outer-loop statement must be the inner counted loop.
    // ---------------------------------------------------------------
    innerLoop = dynamic_cast<const RepeatWhileStmt *>(outerLoop->body[1].get());
    return innerLoop != nullptr;
}

void SimdLoopPlanner::convertInnerLoopToCountedLoop()
{
    innerCountedLoop = convertToCountedLoop(*innerLoop, innerValues);
}

bool SimdLoopPlanner::validateInnerLoopIndex() const
{
    // ----------------------------------------------------------
    // The inner loop must must be the accumulation and increment
    //
    // Its last two statements must be:
    //
    //     total = total + calculation(...)
    //     j = j + 1
    //
    // The accumulation is translated into SIMD simdLoop, while
    // the final increment is handled by the counted-loop plan.
    // Let's make sure the 'j' indexVar is the same 'j=0'
    // ----------------------------------------------------------
    return innerInitializer && innerCountedLoop && innerCountedLoop->indexVar == innerInitializer->name &&
           innerLoop->body.size() >= innerTailStatements;
}

bool SimdLoopPlanner::findAccumulatorUpdate()
{
    // ----------------------------------------------------------------
    // The statement immediately before the inner index increment
    // must add a calculation's result to an existing integer variable.
    //   total = total + calc(...)
    // ----------------------------------------------------------------
    const auto accumulation = getLoopAccumulation(
        *innerLoop->body[innerLoop->body.size() - innerTailStatements], initialVars, *innerCountedLoop);

    if (!accumulation)
        return false;

    total.emplace(*accumulation);

    return true;
}

bool SimdLoopPlanner::validateAccumulator() const
{
    // ------------------------------------------------------------
    // The accumulator cannot also be either loop's index or limit.
    // In particular, the inner loop limit cannot depend directly
    // on the outer index: its iteration count must remain constant
    // across all outer-loop iterations.
    //
    // The accumulator must be an integer because this plan produces
    // an integer result from the accumulated calculations.
    // ------------------------------------------------------------
    return outerCountedLoop->indexVar != total->name && !isSameVar(outerCountedLoop->loopLimit, total->name) &&
           !isSameVar(innerCountedLoop->loopLimit, outerCountedLoop->indexVar) && initialVars.at(total->name).IS_INT;
}

bool SimdLoopPlanner::validateFinalResultStatement() const
{
    // -----------------------------------------------------------
    // After the outer loop, the program must return or print the
    // total/accumulator. Other statements are not supported as
    // the final use of the accumulated result.
    // -----------------------------------------------------------
    const auto &lastStmt = *body.back();
    const auto *result = dynamic_cast<const ReturnStmt *>(&lastStmt);
    const auto *print = dynamic_cast<const PrintStmt *>(&lastStmt);

    return isSameVar(result ? result->value.get() : print ? print->message.get() : nullptr, total->name);
}

void SimdLoopPlanner::findCalledMethod()
{
    // ----------------------------------------------------------
    // The accumulated calculation must be a method call on self.
    // ----------------------------------------------------------
    call = expressionAs<MethodCallExpr>(total->value);
    method = call ? std::dynamic_pointer_cast<Method>(call->method) : nullptr;
}

bool SimdLoopPlanner::validateMethodCall() const
{
    // -----------------------------------------------------------------
    // The method must have a definition, must be called on the current
    // object, and must belong to the class containing the outer loop.
    // This prevents optimizing calls to unrelated objects or methods
    // whose definitions are not available to this planner.
    // -----------------------------------------------------------------
    if (!method || !method->definition || !isSameVar(call->object.get(), SELF_VARIABLE) ||
        !std::ranges::any_of(klass.body, [&](const auto &member) { return member.get() == method->definition; }))
        return false;

    // ----------------------------------------------------------------
    // The SIMD planner uses the method's arguments in parameter order.
    // Explicit argument indices are accepted only when they match that
    // order (0, 1, 2, ...).
    // ----------------------------------------------------------------
    for (std::size_t i = 0; i < call->argIndices.size(); ++i)
        if (call->argIndices[i] != i)
            return false;

    return true;
}

void SimdLoopPlanner::storeOuterLoopInformation()
{
    auto &plan = simdLoopBody;

    // --------------------------------------------------------------
    // Store the outer loop's initial index and number of iterations.
    // --------------------------------------------------------------
    plan.initialIndexValue = outerCountedLoop->indexInitialValue;
    plan.iterationCount = outerCountedLoop->iterationsCount();
}

void SimdLoopPlanner::storeInitialAccumulatorValue()
{
    auto &plan = simdLoopBody;

    // ----------------------------------------------------------------
    // Preserve the accumulator's initial value for the SIMD execution.
    //  ---------------------------------------------------------------
    plan.initialAccumulatorValue = static_cast<std::uint32_t>(initialVars.at(total->name).intValue);
}

void SimdLoopPlanner::initializeSimdPlan()
{
    auto &plan = simdLoopBody;
    plan.outerIndexSlot = plan.tempSlotCount++;
    plan.innerIndexSlot = plan.tempSlotCount++;

    // -------------------------------------------------------------------
    // Make the method's initial numeric variables available as constants
    // when translating the calculations inside the inner loop.
    // The accumulator is excluded because it is handled separately.
    // -------------------------------------------------------------------
    for (const auto &[name, value] : initialVars)
        if (name != total->name)
            simdVars.emplace(name, toSimdNumber(value));

    // ------------------------------------------------------------
    // The loop indexes are stored in dedicated SIMD storage slots.
    // ------------------------------------------------------------
    simdVars.insert_or_assign(outerCountedLoop->indexVar, FloatingSimdOperand{.slot = plan.outerIndexSlot});
    simdVars.insert_or_assign(innerCountedLoop->indexVar, FloatingSimdOperand{.slot = plan.innerIndexSlot});
}

bool SimdLoopPlanner::convertInnerLoopDeclarations()
{
    auto &plan = simdLoopBody;

    // -----------------------------------------------------------
    // Every statement before the accumulation and index increment
    // must be a variable declaration that can be translated into
    // floating-point SIMD calculations.
    // -----------------------------------------------------------
    for (std::size_t i = 0; i + innerTailStatements < innerLoop->body.size(); ++i)
    {
        const auto assignment = getAssignStmt(*innerLoop->body[i]);
        if (!assignment || !assignment->isVarCreation || assignment->name == total->name ||
            !convertAssignmentToSimd(
                *assignment,
                simdVars,
                /*persistentVarSlots*/ {},
                plan.innerLoop,
                plan.tempSlotCount,
                allowDivision))

            return false;
    }

    return true;
}

bool SimdLoopPlanner::convertMethodArguments()
{
    auto &plan = simdLoopBody;

    // -------------------------------------------------------
    // Translate the method arguments into SIMD calculations.
    // Every argument must produce a double-precision operand.
    // -------------------------------------------------------
    for (const auto &argument : call->args)
    {
        const auto operand = convertExpressionToFloatingSimd(
            argument.get(), simdVars, plan.innerLoop, plan.tempSlotCount, allowDivision);

        if (!operand || !operand->isDouble)
            return false;

        simdArgs.push_back(*operand);
    }

    return true;
}

void SimdLoopPlanner::assignSimdRegisters()
{
    auto &body = simdLoopBody;
    if (!body.iterationCount || !innerCountedLoop->iterationsCount() || !body.maxIterations)
        return;

    // --------------------------------------------------------------
    // YMM0 and YMM1 are reserved for loading operands.
    // YMM2 holds the active-lane mask.
    // YMM3 holds the iteration counts.
    //
    // The remaining registers (YMM4–YMM15) can hold temporary slots.
    // Assign registers to the slots with the most accesses to
    // reduce memory loads and stores during recurrence execution.
    // --------------------------------------------------------------
    constexpr unsigned firstAvailableRegister = 4;
    constexpr unsigned lastAvailableRegister = 15;

    // ------------------------------------------------------------
    // Count how many times each temporary slot is read or written.
    // ------------------------------------------------------------
    std::vector<unsigned int> calculateSlotAccess(body.tempSlotCount);
    const auto calculateSlotReads = [&](const FloatingSimdOperand &operand)
    {
        if (!operand.isConstant)
            calculateSlotAccess[operand.slot]++;
    };

    for (const auto *section : {&body.opsBeforeIfThenReturn, &body.opsAfterIfThenReturn})
    {
        for (const auto &instruction : *section)
        {
            calculateSlotAccess[instruction.resultSlot]++;
            calculateSlotReads(instruction.left);

            if (instruction.operation != FloatingSimdOperation::Copy)
                // It's an arithmethic operation
                calculateSlotReads(instruction.right);
        }
    }
    calculateSlotReads(body.leftIfValue);
    calculateSlotReads(body.rightIfValue);

    // ----------------------------------------------------------
    // Assign an YMM register to slots with the most accesses.
    // Slots without an assigned register continue to use memory.
    // ----------------------------------------------------------
    constexpr auto registerCount = lastAvailableRegister - firstAvailableRegister + 1;
    std::vector<std::size_t> selectedSlots;
    selectedSlots.reserve(registerCount);
    while (selectedSlots.size() < registerCount)
    {
        const auto mostUsed = std::max_element(calculateSlotAccess.begin(), calculateSlotAccess.end());

        if (mostUsed == calculateSlotAccess.end() || *mostUsed == 0)
            break;

        selectedSlots.push_back(static_cast<std::size_t>(mostUsed - calculateSlotAccess.begin()));
        *mostUsed = 0; // Set to zero so it not retrieved in the next iteration.
    }

    // --------------------------------------------------------------------
    // Assign registers in slot order so that lower-numbered slots receive
    // lower-numbered YMM registers for better human inspection. Slots not
    // selected for a register use stack memory.
    // --------------------------------------------------------------------
    std::ranges::sort(selectedSlots);

    auto &registersAssignedToSlots = body.registersAssignedToSlots;
    registersAssignedToSlots.resize(body.tempSlotCount);

    auto reg = firstAvailableRegister;
    for (const auto slot : selectedSlots)
        registersAssignedToSlots[slot] = reg++;
}

void SimdLoopPlanner::attachSimdLoopPlan()
{
    auto &plan = simdLoopBody;
    // --------------------------------------------------------
    // Attach the SIMD plan to the outer loop.
    // JIT can use this plan instead of running the normal loop
    // --------------------------------------------------------
    outerLoop->simdLoopPlan = std::make_shared<SimdLoopPlan>(SimdLoopPlan{
        .resultVariableName = total->name,
        .firstLaneIndex = innerCountedLoop->indexInitialValue,
        .iterationCount = innerCountedLoop->iterationsCount(),
        .outerIndexName = outerCountedLoop->indexVar,
        .innerIndexName = innerCountedLoop->indexVar,
        .calledMethodName = klass.name + "." + method->name,
        .simdLoopBody = std::move(plan)});
}

bool SimdLoopPlanner::planMethodSimdLoop()
{
    readMethodInitializers();

    if (!validateMethodStructure())
        return false;

    findMethodLoop();
    convertMethodLoopToCountedLoop();
    if (!validateMethodLoop())
        return false;

    simdLoopBody.maxIterations = countedLoop->iterationsCount();

    // ----------------------------------------------------------------------
    // The arguments supplied to the method being optimized have already been
    // converted into SIMD operands. However, the method has its own local
    // variables, so discard the previous method's variable-to-slot bindings
    // before associating this method's parameters with its own SIMD slots.
    // ----------------------------------------------------------------------
    simdVars.clear();
    if (!associateMethodArguments())
        return false;

    if (!allocatePersistentVarSlots())
        return false;

    if (!convertCalculationsBeforeIfThenReturn())
        return false;

    if (!convertIfThenReturnCondition())
        return false;

    if (!convertCalculationsAfterIfThenReturn())
        return false;

    return validateIfThenReturnWasFound();
}

void SimdLoopPlanner::readMethodInitializers()
{
    const auto &body = method->definition->body;
    nextInstruction = readInitializerStmts(body, initial);
}

bool SimdLoopPlanner::validateMethodStructure() const
{
    const auto &body = method->definition->body;

    // ------------------------------------------------------------------
    // After the initializers, a recurrence has a loop and a final return.
    //
    // Supported method structure:
    //
    //     create x = 0.0
    //     create y = 0.0
    //
    //     repeat while i < limit:
    //         x = x + ...
    //
    //         if x > limit:
    //             return i
    //         amen
    //
    //         y = y + ...
    //         i = i + 1
    //     amen
    //
    //     return limit
    //
    // Initializers must come first, followed by exactly one counted loop
    // and one final return. The loop must contain exactly one early-return
    // if statement, with calculations both before and after that check.
    // ----------------------------------------------------------------
    // The method must have a parameter list and exactly two statements
    // after its initializers: the loop and the final return.
    // ----------------------------------------------------------------
    constexpr std::size_t recurrenceStatements = 2;
    return body.size() == nextInstruction + recurrenceStatements && method->definition->params;
}

void SimdLoopPlanner::findMethodLoop()
{
    const auto &body = method->definition->body;
    loop = dynamic_cast<const RepeatWhileStmt *>(body[nextInstruction].get());
}

void SimdLoopPlanner::convertMethodLoopToCountedLoop()
{
    countedLoop = loop ? convertToCountedLoop(*loop, initial) : std::nullopt;
}

bool SimdLoopPlanner::validateMethodLoop() const
{
    const auto &body = method->definition->body;
    const auto *last = dynamic_cast<const ReturnStmt *>(body.back().get());
    const Value *lastValue = last ? getConstantValue(last->value.get(), {}) : nullptr;

    // ------------------------------------------------------------------------
    // The loop index must start at zero so its final value equals the
    // number of completed iterations. The limit cannot be negative.
    // The method's final return must be a constant integer equal to that limit.
    // ------------------------------------------------------------------------
    return countedLoop && countedLoop->indexInitialValue == 0 && countedLoop->stopValue >= 0 && lastValue &&
           lastValue->IS_INT && lastValue->intValue == countedLoop->stopValue;
}

bool SimdLoopPlanner::associateMethodArguments()
{
    const auto params = method->definition->params->getParameterNames();

    // -------------------------------------------------------------------
    // Every method parameter must have a corresponding SIMD argument.
    // The loop index cannot also be a parameter because the counted-loop
    // plan manages that index separately.
    // -------------------------------------------------------------------
    if (params.size() != simdArgs.size() || std::ranges::find(params, countedLoop->indexVar) != params.end())
        return false;

    for (std::size_t i = 0; i < params.size(); ++i)
        simdVars.emplace(params[i], simdArgs[i]);

    return true;
}

bool SimdLoopPlanner::allocatePersistentVarSlots()
{
    auto &plan = simdLoopBody;
    const auto &body = method->definition->body;

    // --------------------------------------------------------------------
    // Allocate storage for initialized variables in their original source
    // order. This keeps the generated SIMD plan deterministic.
    // --------------------------------------------------------------------
    for (std::size_t i = 0; i < nextInstruction; ++i)
    {
        const auto initializer = getAssignStmt(*body[i]);
        const auto &value = initial.at(initializer->name);

        // ------------------------------------------------
        // The counted-loop plan already manages its index,
        // so it does not need another SIMD storage slot.
        // ------------------------------------------------
        if (initializer->name == countedLoop->indexVar)
            continue;

        // ----------------------------------------------------------------
        // Only double variables can be kept as SIMD persistentVarSlots.
        // Their names must not conflict with parameters, and their storage
        // cannot overlap the loop limit or exceed the available slot count.
        // ----------------------------------------------------------------
        if (!value.IS_DOUBLE || simdVars.contains(initializer->name) || plan.tempSlotCount >= maxTemporarySlots ||
            isSameVar(countedLoop->loopLimit, initializer->name))
            return false;

        const auto slot = plan.tempSlotCount++;
        persistentVarSlots.emplace(initializer->name, slot);
        simdVars.emplace(initializer->name, FloatingSimdOperand{.slot = slot, .isDouble = true});
        plan.opsBeforeInnerLoop.push_back(FloatingSimdInstruction::Copy(slot, toSimdNumber(value)));
        plan.opsBeforeInnerLoop.back().destinationVarname = initializer->name;
    }

    return true;
}

bool SimdLoopPlanner::convertCalculationsBeforeIfThenReturn()
{
    section = &simdLoopBody.opsBeforeIfThenReturn;
    return convertMethodCalculations();
}

bool SimdLoopPlanner::convertIfThenReturnCondition()
{
    if (calculationIndex + 1 == loop->body.size())
        return true; // Let the final check reject a missing early return.

    const auto *exit = dynamic_cast<const IfStmt *>(loop->body[calculationIndex].get());
    if (!exit || !convertEarlyReturnCondition(exit))
        return false;

    ++calculationIndex;
    return true;
}

bool SimdLoopPlanner::convertCalculationsAfterIfThenReturn()
{
    return convertMethodCalculations();
}

bool SimdLoopPlanner::validateIfThenReturnWasFound() const
{
    const auto &plan = simdLoopBody;
    // -----------------------------------------------------------------
    // The method must contain the required early-return check.
    // Without it, there would be no opsAfterIfThenReturn section.
    // -----------------------------------------------------------------
    return section == &plan.opsAfterIfThenReturn;
}

bool SimdLoopPlanner::convertMethodCalculations()
{
    auto &plan = simdLoopBody;

    // ----------------------------------------------
    // The final loop statement increments the index.
    // The counted-loop plan handles that increment,
    // so it must not become a SIMD calculation.
    // ----------------------------------------------
    for (; calculationIndex + 1 < loop->body.size(); ++calculationIndex)
    {
        const auto i = calculationIndex;
        if (const auto *exit = dynamic_cast<const IfStmt *>(loop->body[i].get()))
        {
            if (section == &plan.opsBeforeIfThenReturn)
                break; // The next planning step converts this condition.

            return convertEarlyReturnCondition(exit); // A second condition is rejected.
        }

        const auto assignment = getAssignStmt(*loop->body[i]);

        // ----------------------------------------------------------
        // Every other statement must be an assignment that can be
        // converted to SIMD instructions. The loop index is managed
        // separately and cannot be assigned here.
        // ----------------------------------------------------------
        if (!assignment || assignment->name == countedLoop->indexVar ||
            !convertAssignmentToSimd(*assignment, simdVars, persistentVarSlots, *section, plan.tempSlotCount, false))
            return false;
    }

    return true;
}

bool SimdLoopPlanner::convertEarlyReturnCondition(const IfStmt *exit)
{
    auto &plan = simdLoopBody;

    // -----------------------------------------------------------------------
    // Exactly one 'early-return if' is supported.
    // It must have no otherwise branch and must contain only one return stmt.
    // It must also appear after the calculations before the check.
    // -----------------------------------------------------------------------
    if (section != &plan.opsBeforeIfThenReturn || !exit->otherwiseBranch.empty() || exit->thenBranch.size() != 1)
        return false;

    const auto *result = dynamic_cast<const ReturnStmt *>(exit->thenBranch.front().get());
    const auto *ifStmt = expressionAs<BinaryExpr>(exit->condition.get());

    // ----------------------------------------------------------------------
    // The early return must return the loop index.
    // The if must compare two values using either greater-than or less-than.
    // ----------------------------------------------------------------------
    if (!result || !isSameVar(result->value.get(), countedLoop->indexVar) || !ifStmt ||
        (ifStmt->op.type != TokenType::GREATER && ifStmt->op.type != TokenType::LESS))
        return false;

    const auto left =
        convertExpressionToFloatingSimd(ifStmt->left.get(), simdVars, *section, plan.tempSlotCount, false);
    const auto right =
        convertExpressionToFloatingSimd(ifStmt->right.get(), simdVars, *section, plan.tempSlotCount, false);

    // --------------------------------------------
    // Both sides of the exit condition must be
    // convertible to floating-point SIMD operands.
    // --------------------------------------------
    if (!left || !right)
        return false;

    plan.leftIfValue = *left;
    plan.rightIfValue = *right;
    plan.returnWhenLeftValueIsGreater = ifStmt->op.type == TokenType::GREATER;

    // ------------------------------------------------------
    // All subsequent calculations come after the exit check.
    // ------------------------------------------------------
    section = &plan.opsAfterIfThenReturn;

    return true;
}

} // namespace

void LoopParallelizer::run(std::vector<std::unique_ptr<Stmt>> &program) const
{
    // --------------------------------
    // Check for loops outside methods
    // --------------------------------
    extractCountedSum(program, CountedLoop::Scope::ProgramGlobals);

    // -------------------------
    // Now check inside methods
    // -------------------------
    for (const auto &statement : program)
        if (const auto *klass = dynamic_cast<const CreateClassStmt *>(statement.get()))
            for (const auto &member : klass->body)
                if (const auto *method = dynamic_cast<const CreateMethodStmt *>(member.get()))
                {
                    extractCountedSum(method->body, CountedLoop::Scope::MethodLocals); // total = total + i*i
                    SimdLoopPlanner(*klass, method->body).plan();                      // total = total + function()
                }
}
