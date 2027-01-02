#pragma once

#include <functional>

class MainWindow;

// Everything main() does. `ready` is called with the first window before it is shown; the
// start benchmark uses it to find out when the folder was painted.
int runApplication(int argc, char **argv, std::function<void(MainWindow &)> ready = {});
