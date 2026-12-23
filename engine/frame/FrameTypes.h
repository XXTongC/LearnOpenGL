#pragma once

#include <cstdint>

// M2: FrameTime moved to engine/frame/FrameTime.h (C02 deriveTime). FrameHeader
// keeps its |time| member; the type is now the full derived time.
#include "FrameTime.h"

namespace GL_FRAME
{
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
