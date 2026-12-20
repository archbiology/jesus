#pragma once

#include "../expr/interval_expr_rule.hpp"
#include "ast/stmt/wait_stmt.hpp"

/**
 * @brief Parses `wait <duration> <unit>` statements.
 *
 * Examples:
 *
 *     wait 1.5 minutes
 *     wait 500 ms
 *     wait time seconds
 */
class WaitStmtRule
{
public:
    std::unique_ptr<Stmt> parse(ParserContext &ctx)
    {
        if (!ctx.match(TokenType::WAIT))
            return nullptr;

        IntervalExprRule intervalRule;
        auto interval = intervalRule.parse(ctx);

        return std::make_unique<WaitStmt>(std::move(interval));
    }
};
