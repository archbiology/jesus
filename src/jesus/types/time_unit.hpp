#pragma once

#include <string>

/**
 * @brief Time units understood by the `wait` command.
 *
 * The language accepts a deliberately small, plain-English set of units.
 * Every unit is normalised to milliseconds before reaching the VM/JIT.
 */
class TimeUnit
{
public:
    enum class Kind
    {
        Milliseconds,
        Seconds,
        Minutes,
        Hours,
        Days,
    };

    // Return true and set unit when name is a recognized unit or abbreviation.
    static bool parseTimeUnit(const std::string &name, Kind &unit);
    static double millisecondsPerUnit(Kind unit);
    static const char *timeUnitName(Kind unit);
};
