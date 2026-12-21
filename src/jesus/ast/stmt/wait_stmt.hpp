#pragma once

#include <stdexcept>

#include "ast/expr/interval_expr.hpp"
#include "stmt.hpp"

REGISTER_FOR_UML(
    WaitStmt,
    .packageName("ast.stmt")
        .parentsList({"Stmt"})
        .fieldsList({"interval"}));

/**
 * @brief Suspends execution for a plain-English duration.
 *
 * Examples:
 *
 *     wait 1.5 minutes
 *     wait 500 ms
 *     wait n seconds
 *
 * Non-positive durations are not errors:
 *  JIT prints a warning to stderr and continues immediately.
 *
 * "Be still before the Lord and wait patiently for him." — Psalm 37:7
 */
class WaitStmt : public Stmt
{
public:
    std::unique_ptr<IntervalExpr> interval;

    explicit WaitStmt(std::unique_ptr<IntervalExpr> interval) : interval(std::move(interval))
    {
    }

    std::string toString() const override
    {
        return "WaitStmt(" + (interval ? interval->toString() : std::string("null")) + ")";
    }

    void accept(StmtVisitor &) const override
    {
        throw std::runtime_error("wait is only supported by the JIT. Run with --jit.");
    }
};
