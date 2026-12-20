#pragma once

#include <memory>

#include "../grammar_rule.hpp"
#include "ast/expr/interval_expr.hpp"

/**
 * @brief Parses the duration part of a `wait` statement.
 *
 * Grammar:
 *
 *     interval := [+|-] <number | variable> <unit>
 *
 * Examples:
 *
 *     wait 1.5 minutes
 *     wait 500 ms
 *     wait time seconds
 */
class IntervalExprRule
{
public:
    std::unique_ptr<IntervalExpr> parse(ParserContext &ctx);
};
