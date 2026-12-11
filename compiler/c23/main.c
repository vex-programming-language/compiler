#include "cli/cli.h"

/**
 * Process entrypoint for the vexc compiler CLI.
 * @param argc argument count
 * @param argv argument vector
 * @return process exit code
 */
int main(int argc, char **argv)
{
    return (int) VexCli_run(argc, argv);
}
