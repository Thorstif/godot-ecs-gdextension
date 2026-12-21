// Prints the name of every enabled native kernel compiled in, one per line,
// for the build manifest. Built with the same kernel sources as the library
// (src/builtin_systems.cpp, systems/*.cpp and any project kernel folder), on
// the build host. Exits nonzero, naming each kernel, if a registration failed:
// a duplicate name, too many parameters, an invalid grid count and so on, or
// if no kernel registered at all.
#include "native.hpp"
#include <cstdio>

int main() {
    const sim::Registry &r = sim::Registry::get();
    int bad = 0;
    for (int i = 0; i < r.problems(); ++i) {
        std::fprintf(stderr, "Sim ECS: native kernel '%s' %s.\n", r.problem_name(i) ? r.problem_name(i) : "",
                     sim::problem_text(r.problem(i)));
        bad = 1;
    }
    if (r.size() == 0) {
        std::fprintf(stderr, "Sim ECS: no native kernels registered.\n");
        bad = 1;
    }
    for (int i = 0; i < r.size(); ++i)
        if (const sim::Kernel *k = r.at(i)) std::printf("%s\n", k->name);
    return bad;
}
