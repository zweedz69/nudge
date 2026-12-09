#pragma once

// The commands that need no display: add, list, done, rm, sync, --help and
// --version. They run on a QCoreApplication, so they work from a script, an
// agent, or the systemd timer, where there is no desktop to connect to.
namespace Cli {

// Whether these arguments ask for the window (none, or `open`).
bool wantsWindow(int argc, char *argv[]);
int run(int argc, char *argv[]);

} // namespace Cli
