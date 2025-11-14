#include "cli/DatabaseEngineCLI.h"
#include "database/DatabaseConfiguration.h"
#include "database/DatabaseEngine.h"

int main()
{
    DatabaseConfiguration cfg{};
    cfg.dataDir = "/Users/amitsingh/LSMDB/LSMEngineApp/data/cli"; // TODO: make configurable

    const auto engine = std::make_shared<DatabaseEngine>(cfg);
    DatabaseEngineCLI cli(engine);
    cli.run();

    return 0;
}
