// The Pikmin 2 executable: the host application running the game's main().
#include "application/host_app.hpp"

#include <cstdio>
#include <cstdlib>
#include <exception>

int pikmin2_main();
extern const char pikmin2_port_version[];

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::printf("Pikmin 2 port %s, build %s\n", pikmin2_port_version, p2::application::build_id());
    int status = 0;
    try {
        status = p2::application::run(argc, argv, pikmin2_main);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "pikmin2: %s\n", error.what());
        status = 1;
    }
    // The game's static objects point into its arena; the console never destroys
    // them, so neither does this process.
    std::fflush(nullptr);
    std::_Exit(status);
}
