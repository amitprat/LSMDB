#pragma once
#include <Header.h>
#include "DatabaseEngineCLI.h"

class TestableCLI : public DatabaseEngineCLI
{
public:
    explicit TestableCLI(const std::shared_ptr<IDatabaseEngine> &engine);

    void executeCommand(const std::string &cmdLine);

    void runTestFile(const std::string &jsonFile);
};
