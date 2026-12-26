#include "Probe.h"
#include "engine/frame/FrameTrace.h"
#define GLFW_EXPOSE_NATIVE_WIN32
#include "GLFW/glfw3.h"
#include "GLFW/glfw3native.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <new>
#include <thread>

namespace T23
{
    namespace
    {
        bool enabled(const char* key)
        {
            char text[8]{};
            size_t length{};
            return getenv_s(&length, text, sizeof text, key) == 0 && length == 2 && text[0] == '1';
        }
        unsigned target{}, sequence{}, pauseMs{};
        long long callback{};
        int pos(unsigned id) { return 390 + static_cast<int>(id % 211); }
    }

    thread_local unsigned source{};
    static FILE* gpu{};
    static long long longestWait{};
    static unsigned waitCount{};
    void waited(long long ns)
    {
        longestWait = (std::max)(longestWait, ns);
        ++waitCount;
    }
    bool cpuOnly()
    {
        static const bool cpu = enabled("DSH_T23_CPU");
        return cpu;
    }
    void query(unsigned id, unsigned pass, unsigned long long ns)
    {
        if (gpu) std::fprintf(gpu,"result,%u,%u,%u,%llu\n", source,id,pass,ns);
    }
    void group(unsigned passes, size_t pending)
    {
        if (gpu) std::fprintf(gpu,"issued,%u,%u,%u,%zu\n", source,source,passes,pending);
    }
    bool interactive()
    {
        static const bool active = enabled("DSH_T23_INPUT");
        return active;
    }

    void beforePoll(GLFWwindow* window, unsigned id)
    {
        if (!interactive() || id < 2) return;
        static const bool stalls = enabled("DSH_T23_PAUSE");
        pauseMs = stalls ? (id == 31 ? 25 : id == 61 ? 90 : id == 91 ? 400 : 0) : 0;
        if (pauseMs) std::this_thread::sleep_for(std::chrono::milliseconds(pauseMs));
        target = id;
        callback = 0;
        // Only this verification window. No system cursor motion or global input.
        if (!PostMessageW(glfwGetWin32Window(window), WM_MOUSEMOVE, 0, MAKELPARAM(pos(id), 318)))
            std::abort();
    }

    void cursor(double x, double y)
    {
        if (target && x >= 620 && x < 1620 && y >= 321 && y < 400)
        {
            const auto seq = static_cast<unsigned>(x - 620) + static_cast<unsigned>(y - 321) * 1000;
            std::printf("T23Arrival id=%u seq=%u callback=%lld\n", target, seq, GL_FRAME::FrameTrace::nowNs());
        }
        if (target && !callback && x == pos(target) && y == 318)
        {
            callback = GL_FRAME::FrameTrace::nowNs();
            sequence = target;
        }
    }

    void sampled(unsigned id, long long raw, double dt)
    {
        if (!interactive() || id < 2) return;
        const auto now = GL_FRAME::FrameTrace::nowNs();
        std::printf("T23Input id=%u seq=%u callback=%lld sampled=%lld raw=%lld dt=%.9f pause=%u\n",
                    id, sequence, callback, now, raw, dt, pauseMs);
        target = 0;
    }

    namespace
    {
        // No heap allocations inside the accounting hooks. Track allocation
        // origin across receipt retirement, even if a different thread frees it.
        struct Entry { void* address; size_t bytes; Region region; };
        constexpr size_t mask = (1u << 20) - 1;
        Entry table[mask+1]{};
        SRWLOCK guard = SRWLOCK_INIT;
        thread_local Region active{};
        std::atomic_bool accounting{};
        size_t live[Count]{}, peak[Count]{}, total[Count]{};
        size_t upload{}, uploadPeak{}, calls{}, maxCalls{};
        PFNGLBUFFERDATAPROC dataFn{};
        PFNGLBUFFERSUBDATAPROC subFn{};
        void APIENTRY data(GLenum t, GLsizeiptr bytes, const void* p, GLenum hint)
        {
            if (active == Render && p && bytes > 0) { upload += bytes; ++calls; }
            dataFn(t, bytes, p, hint);
        }
        void APIENTRY sub(GLenum t, GLintptr offset, GLsizeiptr bytes, const void* p)
        {
            if (active == Render && p && bytes > 0) { upload += bytes; ++calls; }
            subFn(t, offset, bytes, p);
        }
        size_t key(void* p) { return ((reinterpret_cast<size_t>(p) >> 4) * 2654435761u) & mask; }
    }
    void add(void* p, size_t bytes)
    {
        if (!active) return;
        AcquireSRWLockExclusive(&guard);
        size_t i = key(p);
        for (size_t n = 0; table[i].address; ++n)
        {
            if (n >= mask - 1) std::abort();
            i = (i+1) & mask;
        }
        table[i] = {p, bytes, active};
        live[active] += bytes;
        total[active] += bytes;
        peak[active] = (std::max)(peak[active], live[active]);
        ReleaseSRWLockExclusive(&guard);
    }
    void remove(void* p)
    {
        if (!accounting || !p) return;
        AcquireSRWLockExclusive(&guard);
        size_t i = key(p);
        while (table[i].address && table[i].address != p) i = (i+1) & mask;
        if (table[i].address)
        {
            live[table[i].region] -= table[i].bytes;
            // Backshift deletion maintains the probe chain without tombstones.
            for (size_t j = (i+1)&mask; table[j].address; j = (j+1)&mask)
            {
                const auto k = key(table[j].address);
                if (((j-k)&mask) > ((i-k)&mask)) { table[i] = table[j]; i = j; }
            }
            table[i] = {};
        }
        ReleaseSRWLockExclusive(&guard);
    }
    Scope::Scope(Region region) : saved(active)
    {
        if (!accounting) return;
        active = region;
        if (region == Render) upload = calls = 0;
    }
    Scope::~Scope()
    {
        if (active == Render)
        {
            uploadPeak = (std::max)(uploadPeak, upload);
            maxCalls = (std::max)(maxCalls, calls);
        }
        active = saved;
    }
    void install()
    {
        if (enabled("DSH_PROFILE_SNAPSHOT") && !cpuOnly())
            fopen_s(&gpu, "out/t23-gpu.csv", "w");
        if (!enabled("DSH_T23_MEMORY")) return;
        dataFn = glad_glBufferData;
        subFn = glad_glBufferSubData;
        glad_glBufferData = data;
        glad_glBufferSubData = sub;
        accounting = true;
    }
    void finish()
    {
        if (gpu) { std::fclose(gpu); gpu = nullptr; }
        std::printf("T23Wait count=%u longestNs=%lld\n", waitCount, longestWait);
        if (!accounting) return;
        accounting = false;
        glad_glBufferData = dataFn;
        glad_glBufferSubData = subFn;
        for (unsigned i=1; i<Count; ++i)
            std::printf("T23Region id=%u peak=%zu live=%zu cumulative=%zu\n",i,peak[i],live[i],total[i]);
        std::printf("T23Upload peak=%zu calls=%zu\n", uploadPeak, maxCalls);
    }
}

// The probe executable is separate from both wall-clock binaries.
void* operator new(size_t bytes)
{
    auto* p = std::malloc(bytes ? bytes : 1);
    if (!p) throw std::bad_alloc();
    T23::add(p, bytes);
    return p;
}
void operator delete(void* p) noexcept { T23::remove(p); std::free(p); }
void operator delete(void* p, size_t) noexcept { ::operator delete(p); }
void* operator new[](size_t n) { return ::operator new(n); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, size_t) noexcept { ::operator delete(p); }
