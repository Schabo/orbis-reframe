#pragma once

#include <cstdio>
#include <stdexcept>
#include <string>

// How the command-line tools that write a video stop on an error: the message
// on stderr, then exit code 1 -- after everything open has been closed.
// std::exit() would leave the encoder and the decoder open, and NVIDIA's
// libraries then wait in their exit handlers for good.
namespace tools {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Printed here rather than where it's caught: said even if closing hangs.
[[noreturn]] inline void die(const std::string &what)
{
    std::fprintf(stderr, "error: %s\n", what.c_str());
    throw Error(what);
}

// The tool's main: `run`'s exit code, or 1 where it stopped with die().
inline int runTool(int (*run)(int, char **), int argc, char **argv)
{
    try {
        return run(argc, argv);
    } catch (const Error &) {
        return 1;
    }
}

} // namespace tools
