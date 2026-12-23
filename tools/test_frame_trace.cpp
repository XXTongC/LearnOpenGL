#include "engine/frame/FrameTrace.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace
{
    using namespace GL_FRAME;

    void require(bool condition, const char* message)
    {
        if (!condition)
            throw std::runtime_error(message);
    }

    GpuSample pending(Id frame, Id view = 1, std::string pass = "Opaque")
    {
        return { "run", frame, view, std::move(pass), 0, GpuStatus::Pending, {}, 0 };
    }

    GpuSample ready(Id frame, Id view = 1, std::string pass = "Opaque")
    {
        auto result = pending(frame, view, std::move(pass));
        result.status = GpuStatus::Ready;
        result.durationNs = 580000;
        result.readAtFrame = 44;
        return result;
    }

    void testIdentityAndLateGpu()
    {
        FrameTrace trace;
        trace.reset("run", TraceMode::Gpu);
        require(trace.mode() == TraceMode::Gpu && trace.runId() == "run", "reset run identity");
        require(trace.beginFrame(41), "begin frame 41");
        require(trace.recordSpan({ "run", 41, 0, TraceStage::World, "GT", 1000, 2000, {} }), "world span");
        require(trace.expectGpu(pending(41)), "expect first query");
        require(trace.expectGpu(pending(41, 2)), "same pass, different view");
        require(trace.expectGpu(pending(41, 2, "VFX")), "same view, separate pass");
        require(!trace.expectGpu(pending(41)), "duplicate expectation rejected");
        require(trace.counters().pendingGroups == 2, "group by frame and view");
        require(trace.beginFrame(42) && trace.beginFrame(43) && trace.beginFrame(44), "advance frames");
        require(trace.recordSpan({ "run", 41, 0, TraceStage::Swap, "GT", 4000, 5000, "driver" }), "late swap for source frame");
        require(trace.attachGpu(ready(41)), "late query attaches to 41");
        require(!trace.attachGpu(ready(41)), "duplicate GPU readback rejected");
        auto unknown = ready(44);
        require(!trace.attachGpu(unknown), "unknown query rejected");
        auto unknownFrame = ready(45);
        unknownFrame.readAtFrame = 45;
        require(!trace.attachGpu(unknownFrame), "unknown frame rejected");
        auto staleRun = ready(41, 2);
        staleRun.runId = "earlier";
        require(!trace.attachGpu(staleRun), "wrong run rejected");
        require(trace.find(44)->gpu.empty(), "result must not leak onto CPU readback frame");
        const auto first = trace.find(41);
        require(first.has_value() && first->gpu.size() == 3, "source frame retains 3 records");
        require(first->gpu[0].durationNs == 580000 && first->gpu[0].readAtFrame == 44, "duration and readback identity");
        require(first->gpu[1].status == GpuStatus::Pending, "second view remains pending");
        require(trace.attachGpu(ready(41, 2)), "second view resolves independently");
        trace.closePendingGpu("shutdown");
        require(trace.find(41)->gpu[2].status == GpuStatus::Missing, "unresolved GPU becomes missing");
        require(trace.counters().pendingGroups == 0, "shutdown clears pending groups");
        require(trace.counters().readyGpu == 2 && trace.counters().missingGpu == 1, "terminal sample counters");
        require(trace.counters().duplicate == 2 && trace.counters().unknown == 2 && trace.counters().runMismatch == 1, "rejection counters");
        std::ostringstream csv;
        require(trace.writeCsv(csv), "CSV export");
        require(csv.str().find("580000,44") != std::string::npos, "source readback CSV");
        require(csv.str().find("Missing") != std::string::npos, "missing sample CSV");
    }

    void testBoundsAndArchive(const std::filesystem::path& path)
    {
        FrameTrace trace;
        trace.reset("run", TraceMode::Gpu);
        require(trace.openCsv(path), "open export before first frame");
        for (Id id = 1; id <= 8; ++id)
        {
            require(trace.beginFrame(id), "register frame");
            require(trace.expectGpu(pending(id)), "expect bounded query group");
        }
        require(trace.beginFrame(9), "ninth frame");
        require(!trace.expectGpu(pending(9)), "ninth group capacity refusal");
        require(trace.find(9)->gpu.front().status == GpuStatus::Missing, "rejected capacity tracked as missing");
        require(trace.counters().pendingGroups == 8 && trace.counters().pendingLimit == 1, "bounded groups");
        auto resolved = ready(8);
        resolved.readAtFrame = 9;
        require(trace.attachGpu(resolved), "terminal sample frees group");
        require(trace.expectGpu(pending(9, 3)), "capacity available after completion");
        for (Id id = 10; id <= 514; ++id)
            require(trace.beginFrame(id), "advance bounded history");
        require(!trace.find(1).has_value() && !trace.find(2).has_value() && trace.find(3).has_value(), "512 retained frames");
        auto evicted = ready(1);
        evicted.readAtFrame = 514;
        require(!trace.attachGpu(evicted), "evicted sample rejected");
        require(trace.counters().expired == 1 && trace.counters().frameEvictions == 2, "expiry counters");
        require(trace.counters().pendingGroups == 6, "eviction releases groups");
        require(trace.closeCsv(), "archive writes complete retained history");
        require(trace.counters().pendingGroups == 0, "archive close reports unresolved samples");
        require(trace.counters().unarchivedEvictions == 0, "all evictions exported");
        std::ifstream input(path);
        std::string line;
        std::size_t count = 0;
        bool firstMissing = false;
        while (std::getline(input, line))
        {
            ++count;
            if (line.find("run,1,1,") != std::string::npos && line.find("Missing") != std::string::npos)
                firstMissing = true;
        }
        require(count >= 515 && firstMissing, "archive includes evicted missing query and all frames");
    }

    void testOffAndValidation()
    {
        FrameTrace trace;
        trace.reset("run", TraceMode::Off);
        require(!trace.beginFrame(1) && !trace.find(1), "disabled capture stores nothing");
        trace.reset("run", TraceMode::Cpu);
        require(trace.beginFrame(1), "CPU-only capture");
        require(!trace.expectGpu(pending(1)), "CPU mode refuses GPU query registration");
        require(!trace.recordSpan({ "run", 1, 0, TraceStage::World, "GT", 2, 1, {} }), "reversed time rejected");
        require(trace.recordSpan({ "run", 1, 0, TraceStage::Swap, "GT", 2, 3, "driver", {} }), "swap display unknown");
        require(!trace.find(1)->spans[0].displayTimeNs.has_value(), "display time unknown");
        trace.reset("new", TraceMode::Gpu);
        require(trace.beginFrame(1), "new run resets sequence");
        require(!trace.find(2), "new run starts empty");
    }
}

int main(int argc, char** argv)
{
    try
    {
        require(argc == 2, "supply archive output path in temporary test directory");
        testIdentityAndLateGpu();
        testBoundsAndArchive(argv[1]);
        testOffAndValidation();
        std::cout << "FrameTrace T02/T03 tests passed: delayed source, duplicate/unknown/expired, 8 pending groups, 512 frames, shutdown and CSV\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << "FrameTrace failed: " << error.what() << '\n';
        return 1;
    }
}
