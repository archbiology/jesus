#pragma once

/**
 * @brief Represents the type of a token recognized by the lexer.
 *
 * Each token type corresponds to a meaningful symbol or word
 * within the language's syntax.
 */
enum class TokenType
{
    Note,
    Todo,
    Explain,
    BeginNote,
    EndNote,
    Word,        // 6
    Unknown,

    A,              // Reserved for type checking: if varname is 'a' ClassName:...
    AST,            // ast SymbolName (to print the AST)
    BYTECODE,       // bytecode (to print the compiled bytecode)
    VM,             // vm (to print the current vm state/stack)
    IS,             // 'is': ==
    NOT,            // not: !
    AND,            // and
    OR,             // or
    TO,             // to (a to json; father to Son)
    VERSUS,         // versus or vs (it's called XOR, represented as "^" in other languages)
    EQUAL,          // '=' for variable assignments. For 'equality' comparison, we use 'is' and 'is not'
    NOT_EQUAL,      // !=
    GREATER,        // >
    GREATER_EQUAL,  // >=
    LESS,           // <
    LESS_EQUAL,     // <=
    YES,            // 17
    NO,             // 18
    INT,            // 19
    DOUBLE,         // 20
    RAW_STRING,         // With single quotes, like in bash: 'hello world'
    FORMATTED_STRING,   // Double quotes: "Hi, {user}"
    IDENTIFIER,     // varname, attribute
    LEFT_PAREN,     // (
    RIGHT_PAREN,    // )
    LEFT_BRACKET,   // [
    RIGHT_BRACKET,  // ]
    LEFT_BRACE,     // {
    RIGHT_BRACE,    // }

    PLUS,           // +
    MINUS,          // -
    STAR,           // *
    SLASH,          // /
    MOD,            // mod ('%' in other languages)
    ODD,            //
    EVEN,           //
    COLON,          // ':' (Begining of a block)
    SEMICOLON,      // ';' To separate method args by type: int x, y, z; text name, surname
    COMMA,          // ',' To separate var names: int x, y, z
    ARROW,          // '->' To define method return types. purpose praise() -> GloryToGod: amen

    LET,            // let there be Person: amen (class in other langs)
    THERE,          // let there be Person: amen (class in other langs)
    BE,             // let there be Person: amen (class in other langs)
    HAJA,           // haja Luz: amén (portuguese way of creating class)
    FROM,           // let there be SonClass from ParentClass: amen
    PURPOSE,        // create method: purpose praise(): amen
    ALPHA,          // class constructor: __alpha__(): amen
    OMEGA,          // class destructor: __omega__(): amen
    PRIVATE,        // private attributes
    PROTECTED,      // protected attributes
    PUBLIC,         // public attributes
    MY,             // 'I' / 'my': the current instance (this/self)
    ITSELF,         // 'itself': the current class being defined (type self-reference)
    RETURN,         // Function returns: return 144000
    CREATE,         // create days = 7
    TYPE,           // type number Positive > 0
    ASK,            // create int age = ask "What is your age?"
    SAY,            // "say" prints to stdout with new line + flush
    WARN,           // "warn" prints to stderr with new line + flush
    SAYING,         // "saying" prints to stdout without newline or flush
    WARNING,        // "warning" prints to stderr without newline or flush
    RED,            // "red" ANSI color formatter for print
    GREEN,          // "green" ANSI color formatter for print
    BLUE,           // "blue" ANSI color formatter for print
    YELLOW,         // "yellow" ANSI color formatter for print
    BOLD,           // "bold" ANSI style formatter for print
    ITALIC,         // "italic" ANSI style formatter for print
    UPDATE,
    MATCHES,        // create text Confirm matches "(Y|y)es"
    BETEWEEN,       // create real Percentage between 0 and 100

    MALE,           // male
    FEMALE,         // female

    // Week days
    LIGHDAY,        // lighday = Sunday = 1
    SKYDAY,         // skyday = Monday = 2
    TREEDAY,        // treeday = Tuesday = 3
    LAMPDAY,        // lampday = Wednesday = 4
    FISHDAY,        // fishday = Thursday = 5
    WALKDAY,        // walkday = man and animal = Friday = 6
    SHABBAT,        // shabbat = saturday = 7

    REPEAT,         // `repeat` 3 times
    WHILE,          // repeat while count < 100: ... amen
    TIMES,          // repeat 3 `times`
    FOREVER,        // repeat forever: ... amen
    FOREACH,        // foreach key in items: ... amen
    IN,             // foreach key in items: ... amen
    SKIP,           // 'continue' in other languages.
    BREAK,          // loop break

    IF,
    OTHERWISE,

    TRY,
    RESIST,
    REPENT,
    AS,
    ALWAYS,

    DOTS,           // from ... module comes Class
    COME,           // come module; from module come ClassName
    AMEN,           // amen (end of blocks in Jesus lang; '}' in other langs)
    NEWLINE,        // \n

    UNGODLY,

    MEMORY,         // memory   (to inspect memory usage)
    CONFESS,        // confess  (how to confess Jesus Christ as Lord)
    GIANTS,         // giants   (defeat sin, giants, AI)
    BIBLE,          // bible 'john 3:16'

    ON,             // on http '/status': ... amen
    SERVE,          // serve    (builtin http server)
    JSON,           // on http '/api' -> json: amen

    ENUM,           // enum Status: OK amen

    WAIT,           // wait 2 secs
    TIME_UNIT,      // ms, sec, min, hour, day (reserved wait units)

    END_OF_FILE
};
