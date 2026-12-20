#pragma once

#include <string>
#include <vector>
#include "../understanding/core/REGISTER_FOR_UML.hpp"

REGISTER_FOR_UML(
    CLIParser,
    .methodsList({"parse"}));

struct ParsedCLI
{
    bool quiet = false;
    bool keepAst = false;
    bool showHelp = false;
    bool fileExists = false;
    bool showBibleHelp = false;
    bool showConfessHelp = false;
    bool showWarfareHelp = false;
    bool export_language_uml = false;

    bool useVm = false;
    bool useJit = false;
    bool noSimd = false;  // Do not parallelize loops using SIMD/AVX2
    bool printIr = false; // IR = intermediate representation

    std::string filename;          // ex: "serve" or serve.jesus
    std::vector<std::string> args; // everything after the command

    bool isScripture = false;
    std::string scriptureText; // raw text: "john 3:16-18 4:1"
};

class CLIParser
{
public:
    ParsedCLI parse(int argc, char **argv);

    bool looksLikeBibleBook(const std::string &token);
};
