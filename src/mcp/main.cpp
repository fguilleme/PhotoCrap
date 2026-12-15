#include "McpProtocol.h"
int main(int argc, char **argv)
{
    return PhotoCrap::Mcp::runStdioServer(argc, argv, QStringLiteral(PHOTOCRAP_VERSION));
}
