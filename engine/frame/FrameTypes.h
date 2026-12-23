#pragma once

#include <cstdint>

namespace GL_FRAME
{
    using Id = std::uint64_t;
    using Ns = std::int64_t;

    struct Ticket
    {
        Id frameId{ 0 };
        Id sceneEpoch{ 0 };
        Id surfaceEpoch{ 0 };
        Id publicationSeq{ 0 };
        bool operator==(const Ticket&) const = default;
    };

    struct Stamp
    {
        Id documentGeneration{ 0 };
        Id stateRevision{ 0 };
        Id operationSerial{ 0 };
        Id projectionVersion{ 0 };
        bool operator==(const Stamp&) const = default;
    };

    struct FrameTime
    {
        Ns sampledAt{ 0 };
        Ns rawElapsed{ 0 };
        double gameDt{ 0 };
        double worldTime{ 0 };
        double sampleTime{ 0 };
        std::int64_t tick{ 0 };
        bool paused{ false };
        bool clamped{ false };
        bool reset{ false };
    };

    struct FrameHeader
    {
        Ticket ticket;
        Stamp world;
        FrameTime time;
        Id firstInput{ 0 };
        Id lastInput{ 0 };
        Id vfxGeneration{ 0 };
        Id previewToken{ 0 };
    };
}
