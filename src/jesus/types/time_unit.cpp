#include "time_unit.hpp"

#include <stdexcept>

bool TimeUnit::parseTimeUnit(const std::string &name, Kind &unit)
{
    if (name == "ms" || name == "millisecond" || name == "milliseconds")
    {
        unit = Kind::Milliseconds;
        return true;
    }

    if (name == "sec" || name == "secs" || name == "second" || name == "seconds")
    {
        unit = Kind::Seconds;
        return true;
    }

    if (name == "min" || name == "mins" || name == "minute" || name == "minutes")
    {
        unit = Kind::Minutes;
        return true;
    }

    if (name == "hour" || name == "hours")
    {
        unit = Kind::Hours;
        return true;
    }

    if (name == "day" || name == "days")
    {
        unit = Kind::Days;
        return true;
    }

    return false;
}

double TimeUnit::millisecondsPerUnit(Kind unit)
{
    switch (unit)
    {
    case Kind::Milliseconds:
        return 1.0;

    case Kind::Seconds:
        return 1000.0;

    case Kind::Minutes:
        return 60.0 * 1000.0;

    case Kind::Hours:
        return 60.0 * 60.0 * 1000.0;

    case Kind::Days:
        return 24.0 * 60.0 * 60.0 * 1000.0;
    }

    throw std::runtime_error("Unknown time unit");
}

const char *TimeUnit::timeUnitName(Kind unit)
{
    switch (unit)
    {
    case Kind::Milliseconds:
        return "milliseconds";

    case Kind::Seconds:
        return "seconds";

    case Kind::Minutes:
        return "minutes";

    case Kind::Hours:
        return "hours";

    case Kind::Days:
        return "days";
    }

    return "unknown";
}
