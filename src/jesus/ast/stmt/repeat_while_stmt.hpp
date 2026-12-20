#pragma once
#include "stmt.hpp"
#include "../expr/expr.hpp"
#include <memory>
#include <vector>

REGISTER_FOR_UML(
    RepeatWhileStmt,
    .packageName("ast.stmt")
        .parentsList({"Stmt"})
        .fieldsList({"condition", "body"}));

/**
 * @brief
 *
 * repeat while condition:
 *   say "Still going..."
 */
class RepeatWhileStmt : public Stmt
{
public:
    std::unique_ptr<Expr> condition;
    std::vector<std::unique_ptr<Stmt>> body;

    // -----------------------------------
    // Optional SIMD optimization metadata.
    // The condition and body stay scalar.
    // Optional because SIMD is for JIT, but
    // the code could also run with VM.
    // -----------------------------------
    /**
     * @brief Describes a loop that accumulates values calculated without method calls.
     *
     * Example: `total = total + i * i`
     */
    std::shared_ptr<const struct CountedLoop> countedLoop;
    std::shared_ptr<const struct IntegerSumPlan> integerSumPlan;
    std::shared_ptr<const struct DoubleSumPlan> doubleSumPlan;

    /**
     * @brief Describes a loop that accumulates results from independent method calls.
     *
     * Example: `total = total + mandelbrot(x, y)`
     */
    std::shared_ptr<const struct SimdLoopPlan> simdLoopPlan;

    RepeatWhileStmt(
        std::unique_ptr<Expr> condition,
        std::vector<std::unique_ptr<Stmt>> body) : condition(std::move(condition)), body(std::move(body)) {}

    void accept(StmtVisitor &visitor) const override;

    std::string toString() const override
    {
        std::string str = "RepeatWhileStmt(condition: " + condition->toString() + ", body: [";
        bool isFirst = true;

        for (auto &stmt : body)
        {
            if (!isFirst)
                str += ",";

            str += "\n  " + stmt->toString();

            isFirst = false;
        }

        str += "])";

        return str;
    }
};
