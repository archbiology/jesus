#pragma once

#include "combinators/forward_rule.hpp"
#include "grammar_aliases.hpp" // for Number, String, etc.
#include "operators.hpp"

#include "expr/atomic/operators/addition_rule.hpp"
#include "expr/atomic/operators/comparison_rule.hpp"
#include "expr/atomic/operators/equality_rule.hpp"
#include "expr/atomic/operators/logical_and_rule.hpp"
#include "expr/atomic/operators/logical_or_rule.hpp"
#include "expr/atomic/operators/multiplication_rule.hpp"
#include "expr/atomic/operators/versus_rule.hpp"
#include "expr/atomic/operators/convert_to_rule.hpp"

#include "expr/atomic/literals/number_rule.hpp"
#include "expr/atomic/literals/string_rule.hpp"
#include "expr/atomic/literals/formatted_string_rule.hpp"
#include "expr/atomic/literals/format_rule.hpp"
#include "expr/atomic/literals/variable_rule.hpp"
#include "expr/atomic/literals/self_rule.hpp"
#include "expr/atomic/literals/yes_no_rule.hpp"
#include "expr/atomic/literals/born_rule.hpp"
#include "expr/atomic/literals/weekday_rule.hpp"

#include "expr/keyword/confess_rule.hpp"
#include "expr/keyword/giants_rule.hpp"
#include "expr/keyword/bible_expr_rule.hpp"

#include "expr/postfix/get_attr_rule.hpp"

#include "expr/collection/list_rule.hpp"
#include "expr/collection/dict_rule.hpp"

#include "expr/instantiation/instantiation_rule.hpp"
#include "expr/ask_expr_rule.hpp"
#include "expr/conditional_expr_rule.hpp"
#include "expr/interval_expr_rule.hpp"

#include "stmt/print_stmt_rule.hpp"
#include "stmt/create_class_stmt_rule.hpp"
#include "stmt/create_var_type_stmt_rule.hpp"
#include "stmt/create_var_stmt_rule.hpp"
#include "stmt/update_var_stmt_rule.hpp"
#include "stmt/assign_stmt_rule.hpp"
#include "stmt/repeat_stmt_rule.hpp"
#include "stmt/foreach_stmt_rule.hpp"
#include "stmt/if_stmt_rule.hpp"
#include "stmt/try_stmt_rule.hpp"
#include "stmt/resist_stmt_rule.hpp"
#include "stmt/import_module_stmt_rule.hpp"
#include "stmt/inspect_stmt_rule.hpp"
#include "stmt/memory_inspect_stmt_rule.hpp"
#include "stmt/on_stmt_rule.hpp"
#include "stmt/serve_stmt_rule.hpp"
#include "stmt/create_enum_stmt_rule.hpp"
#include "stmt/wait_stmt_rule.hpp"
#include "unary_rule.hpp"

/**
 * @brief Central EBNF-style grammar definition for the Jesus language.
 *
 * “Do your best to present yourself to God as one approved, a worker who does not need to be ashamed and who correctly handles the word of truth.” - 2 Timothy 2:15
 *
 * 🌟 Central place for all EBNF rules (declarative rules)
 *
 * This file contains the full composition of the Jesus language's grammar
 * using modular EBNF-style rules. The goal is clarity, elegance, and maintainability.
 */
namespace grammar
{

    /**
     * @brief Create a forward declaration for ExpressionRule
     *
     * It solves the following problem: Primary refers to ExpressionRule, and ExpressionRule refers to Primary.
     * That's a cyclic dependency — a common issue in recursive descent parsers.
     *
     * It acts as a placeholder that we can define later
     */

    inline auto Unary = std::make_shared<ForwardRule>("Unary");
    inline auto Multiplication = std::make_shared<MultiplicationRule>(Unary);
    inline auto Addition = std::make_shared<AdditionRule>(Multiplication);
    inline auto Comparison = std::make_shared<ComparisonRule>(Addition);
    inline auto Equality = std::make_shared<EqualityRule>(Comparison);
    inline auto LogicalAnd = std::make_shared<LogicalAndRule>(Equality);
    inline auto Versus = std::make_shared<VersusRule>(LogicalAnd, LogicalAnd);
    inline auto LogicalOr = std::make_shared<LogicalOrRule>(Versus);
    inline auto ConvertTo = std::make_shared<ConvertToRule>(LogicalOr);
    inline auto Conditional = std::make_shared<ConditionalExprRule>(ConvertTo);
    inline auto Expression = Conditional;

    inline auto Number = std::make_shared<NumberRule>();
    inline auto String = std::make_shared<StringRule>();
    inline auto FormattedString = std::make_shared<FormattedStringRule>();
    inline auto YesNo = std::make_shared<YesNoRule>(); // yes|no
    inline auto Sex = std::make_shared<BornRule>(); // male|female
    inline auto Weekday = std::make_shared<WeekdayRule>(); // lighday|skyday|treeday|lampday|fishday|walkday|shabbat
    inline auto Confess = std::make_shared<ConfessRule>();
    inline auto Giants = std::make_shared<GiantsRule>();
    inline auto Variable = std::make_shared<VariableRule>();
    inline auto Self = std::make_shared<SelfRule>();
    inline auto Ask = std::make_shared<AskExprRule>();
    inline auto BibleRef = std::make_shared<BibleExprRule>(Expression);
    inline auto List = std::make_shared<ListRule>(Expression);
    inline auto Dict = std::make_shared<DictRule>(Expression);
    inline auto Instantiation = std::make_shared<InstantiationRule>(Expression);

    /**
     * @brief Primary is anything that can be evaluated directly: number, string, or a grouped expression.
     */
    inline auto Primary =
        Number | String | FormattedString | YesNo | Sex | Weekday |
        Confess | Giants | Instantiation | Variable | Self | BibleRef | List | Dict |
        Group(Expression);
    inline auto GetAttribute = std::make_shared<GetAttributeRule>(Primary);
    inline auto Format = std::make_shared<FormatRule>(GetAttribute);

    // ----------
    // Statements
    // ----------
    inline auto Print = std::make_shared<PrintStmtRule>(Expression);
    inline auto CreateVarType = std::make_shared<CreateVarTypeStmtRule>();
    inline auto CreateVar = std::make_shared<CreateVarStmtRule>(Expression, Ask);
    inline auto UpdateVar = std::make_shared<UpdateVarStmtRule>(Expression, Ask);
    inline auto UpdateItem = std::make_shared<AssignStmtRule>(Expression);
    inline auto CreateMethod = std::make_shared<CreateMethodStmtRule>(CreateVar, UpdateVar, Print, UpdateItem);
    inline auto CreateClass = std::make_shared<CreateClassStmtRule>(CreateVar, CreateMethod);
    inline auto RepeatWhile = std::make_shared<RepeatStmtRule>();
    inline auto Foreach = std::make_shared<ForEachStmtRule>();
    inline auto IfStmt = std::make_shared<IfStmtRule>();
    inline auto TryStmt = std::make_shared<TryStmtRule>();
    inline auto ResistStmt = std::make_shared<ResistStmtRule>();
    inline auto ImportModuleStmt = std::make_shared<ImportModuleStmtRule>();
    inline auto InspectStmt = std::make_shared<InspectStmtRule>();
    inline auto MemoryInspectStmt = std::make_shared<MemoryInspectStmtRule>();
    inline auto OnStmt = std::make_shared<OnStmtRule>();
    inline auto ServeStmt = std::make_shared<ServeStmtRule>();
    inline auto CreateEnum = std::make_shared<CreateEnumStmtRule>();
    inline auto Wait = std::make_shared<WaitStmtRule>();

    /**
     * @brief Set the Expression rule to something (for now just Primary)
     *
     *  Expression, in its full form, will later be:
     *  Expression → Or → And → Equality → Comparison → Term → Factor → Primary
     *
     *  But for now, Expression := Primary
     *
     */
    inline void initializeGrammar()
    {
        Unary->setTarget(std::make_shared<UnaryRule>(Format));
    }
}
