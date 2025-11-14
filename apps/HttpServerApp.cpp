#include "LSMHttpServer/LSMHttpServer.h"

int main()
{
    // Simple HTTP server exposing a minimal LSM-backed KV API.
    // TODO: read port and bind address from ConfigManager when available.
    const lsm::LSMHttpServer server(/*port=*/8080);
    server.setBasePath("/v1/lsmdb");
    server.setNumThreads(4);
    server.start(); // blocking

    return 0;
}
