#include "Tests.h"

TestableCLI::TestableCLI(const std::shared_ptr<IDatabaseEngine> &engine) : DatabaseEngineCLI(engine)
{
}

void TestableCLI::executeCommand(const std::string &cmdLine)
{
    std::cout << "DB> " << cmdLine << "\n";

    std::istringstream iss(cmdLine);
    std::ostringstream oss;
    auto oldCoutBuf = std::cout.rdbuf(oss.rdbuf()); // redirect cout

    // Use same logic as run() but only for this command
    std::string cmd;
    iss >> cmd;

    if (cmd == "exit" || cmd == "quit")
    {
        /* skip */
    }
    else if (cmd == "create_db") handleCreateDB(iss);
    else if (cmd == "create_table") handleCreateTable(iss);
    else if (cmd == "use_db") handleUseDB(iss);
    else if (cmd == "put") handlePut(iss);
    else if (cmd == "get") handleGet(iss);
    else if (cmd == "del") handleDel(iss);
    else if (cmd == "range") handleRange(iss);
    else std::cout << "Unknown command: " << cmd << "\n";

    std::cout.rdbuf(oldCoutBuf); // restore cout
    std::cout << oss.str(); // print captured output
    std::cout << "\n";
}

void TestableCLI::runTestFile(const std::string &jsonFile)
{
    std::ifstream in(jsonFile);
    if (!in.is_open()) throw std::runtime_error("Cannot open test file: " + jsonFile);

    json testData;
    in >> testData;

    for (const auto &scenario: testData)
    {
        const auto name = scenario.value("name", "Unnamed");
        std::cout << "\n=== 🧪 Scenario: " << name << " ===\n";

        if (!scenario.contains("commands") || !scenario["commands"].is_array())
        {
            std::cout << "⚠️  No commands found.\n";
            continue;
        }

        for (const auto &cmd: scenario["commands"])
        {
            if (!cmd.is_string()) continue;
            const std::string cmdStr = cmd.get<std::string>();
            if (cmdStr.starts_with("#")) // Allow comments in JSON
            {
                std::cout << "💬 " << cmdStr.substr(1) << "\n";
                continue;
            }
            executeCommand(cmdStr);
        }

        std::cout << "=== ✅ End of " << name << " ===\n";
    }

    std::cout << "=== ✅ All Scenarios completed ===\n";
}
