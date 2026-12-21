#include "interval_expr_rule.hpp"

#include <stdexcept>

#include "ast/expr/literal_expr.hpp"
#include "ast/expr/unary_expr.hpp"
#include "ast/expr/variable_expr.hpp"
#include "types/known_types.hpp"

namespace
{
constexpr const char *SUPPORTED_UNITS = "Supported units:\n"
                                        "  milliseconds, millisecond or ms;\n"
                                        "  seconds, second, sec or secs;\n"
                                        "  minutes, minute, min or mins;\n"
                                        "  hours or hour;\n"
                                        "  days or day.";

std::unique_ptr<Expr> applySign(std::unique_ptr<Expr> value, bool negate, const Token &signToken)
{
    if (!negate)
        return value;

    // ------------------------------------------------------------------
    // Fold `-5` into a literal so `wait -5 seconds` stays a single value
    // for the JIT instead of a unary opcode.
    // ------------------------------------------------------------------
    if (auto literal = dynamic_cast<const LiteralExpr *>(value.get()))
    {
        if (literal->value.IS_INT)
            return std::make_unique<LiteralExpr>(Value(-literal->value.intValue), KnownTypes::INT);

        if (literal->value.IS_DOUBLE)
            return std::make_unique<LiteralExpr>(Value(-literal->value.doubleValue), KnownTypes::DOUBLE);
    }

    return std::make_unique<UnaryExpr>(signToken, std::move(value));
}
} // namespace

std::unique_ptr<IntervalExpr> IntervalExprRule::parse(ParserContext &ctx)
{
    // ------------------------------------------------
    // Parse only numbers and varibles before the unit.
    // Example:
    //  30 seconds
    //  x minutes
    // ------------------------------------------------
    bool negate = false;
    Token signToken(TokenType::PLUS, "+", Value());

    if (ctx.match(TokenType::MINUS))
    {
        negate = true;
        signToken = ctx.previous();
    }
    else if (ctx.match(TokenType::PLUS))
    {
        signToken = ctx.previous();
    }

    std::unique_ptr<Expr> interval;

    if (ctx.matchAny({TokenType::INT, TokenType::DOUBLE}))
    {
        const Token number = ctx.previous();
        auto type = number.type == TokenType::INT ? KnownTypes::INT : KnownTypes::DOUBLE;
        interval = std::make_unique<LiteralExpr>(number.literal, type);
    }
    else if (ctx.match(TokenType::IDENTIFIER))
    {
        const std::string name = ctx.previous().lexeme;
        const std::shared_ptr<CreationType> type = ctx.getVarType(name);

        if (!type->isNumber())
        {
            throw std::runtime_error(
                "wait expects a numeric duration, but '" + name + "' is of type " + type->name +
                ".\nExample:\n  wait 3 secs");
        }

        const VariableAddress address = ctx.resolveVariableAddress(name);
        interval = std::make_unique<VariableExpr>(address, name);
    }
    else
    {
        throw std::runtime_error("Expected a number or numeric variable after 'wait'.\nExample:\n  wait 2 minutes");
    }

    interval = applySign(std::move(interval), negate, signToken);

    if (!ctx.match(TokenType::TIME_UNIT))
    {
        if (ctx.check(TokenType::IDENTIFIER))
        {
            const std::string unknown = ctx.advance().lexeme;
            throw std::runtime_error("Unknown time unit: " + unknown + ".\n" + SUPPORTED_UNITS);
        }

        throw std::runtime_error(std::string("Expected a time unit after the wait duration.\n") + SUPPORTED_UNITS);
    }

    const Token unitToken = ctx.previous();
    TimeUnit::Kind unit;
    if (!TimeUnit::parseTimeUnit(unitToken.lexeme, unit))
        throw std::runtime_error("Unknown time unit '" + unitToken.lexeme + "'.\n" + SUPPORTED_UNITS);

    return std::make_unique<IntervalExpr>(std::move(interval), unit);
}
