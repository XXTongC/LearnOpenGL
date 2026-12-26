#pragma once
#include <cstddef>
// Linked only by the opt-in T23 evidence build.
struct GLFWwindow;
namespace T23
{
    extern thread_local unsigned source;
    bool cpuOnly();
    void query(unsigned id, unsigned pass, unsigned long long ns);
    void group(unsigned passes, size_t pending);
    void waited(long long ns);
    bool interactive();
    void beforePoll(GLFWwindow* window, unsigned id);
    void cursor(double x, double y);
    void sampled(unsigned id, long long raw, double dt);
    enum Region { None, Odd, Even, Render, Capture, Count };
    struct Scope
    {
        explicit Scope(Region region);
        ~Scope();
        Region saved;
    };
    void install();
    void finish();
}
