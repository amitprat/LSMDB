#pragma once
#include <string>

class IAsyncLogger
{
public:
    virtual ~IAsyncLogger() = default;

    virtual void log(const std::string &msg) = 0;
};
