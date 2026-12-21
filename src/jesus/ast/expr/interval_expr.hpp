#pragma once

#include <memory>
#include <stdexcept>
#include <string>

#include "expr.hpp"

#include "types/known_types.hpp"
#include "types/time_unit.hpp"

REGISTER_FOR_UML(
    IntervalExpr,
    .packageName("ast.expr")
        .parentsList({"Expr"})
        .fieldsList({"value", "unit"}));

/**
 * @brief A duration written in plain English, such as `1.5 minutes` or `500 ms`.
 *
 * `value` is the numeric part (a literal or a variable),
 * and `unit` says how it must be scaled. The JIT compiler uses both to
 * calculate the duration in milliseconds.
 *
 * "He made the moon to mark the seasons, and the sun knows when to go down."
 * — Psalm 104:19
 */
class IntervalExpr : public Expr
{
public:
    std::unique_ptr<Expr> value;
    TimeUnit::Kind unit;

    IntervalExpr(std::unique_ptr<Expr> value, TimeUnit::Kind unit) : value(std::move(value)), unit(unit)
    {
    }

    Value evaluate(std::shared_ptr<Heart>) const override
    {
        throw std::runtime_error("wait is only supported by the JIT. Run with --jit.");
    }

    Value accept(ExprVisitor &) const override
    {
        return evaluate(nullptr);
    }

    std::shared_ptr<CreationType> getReturnType(ParserContext &) const override
    {
        return KnownTypes::DOUBLE;
    }

    bool canEvaluateAtParseTime() const override
    {
        return value && value->canEvaluateAtParseTime();
    }

    std::string toString() const override
    {
        return "IntervalExpr(" + (value ? value->toString() : std::string("null")) + " " +
               TimeUnit::timeUnitName(unit) + ")";
    }
};
