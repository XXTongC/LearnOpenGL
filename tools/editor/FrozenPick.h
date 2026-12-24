#pragma once

#include <cstdint>

#include <glm/glm.hpp>

#include "SelectionIdentity.h"

namespace GL_EDITOR
{
	// M9 (09 C, T18): immutable, pointer-free pick candidate frozen for the
	// displayed frame. The GT copies these values from the frame's CPU scene
	// snapshot when the frame is prepared; click and box queries run only on
	// this copy, never on live scene data or on a later frame's matrices.
	//  - key: stable identity minted for this document generation (never a
	//    pointer). key.documentGeneration is the generation the snapshot
	//    belongs to.
	//  - hostOrder: stable scene traversal order of the host the candidate
	//    belongs to (used for deterministic ordering and box de-duplication).
	//  - hasInstance / stableInstanceIndex: instance candidates carry the
	//    host key extended with the stable instance index and instance-set
	//    epoch; host-level candidates have hasInstance == false.
	//  - worldMatrix / localBoundsMin / localBoundsMax: bounds frozen at the
	//    displayed frame. When only a simulated transform changes, these
	//    values still come from the displayed frame.
	struct FrozenPickCandidate
	{
		SelectionKey key{};
		std::uint64_t hostOrder{ 0 };
		std::uint64_t stableInstanceIndex{ 0 };
		bool hasInstance{ false };
		glm::mat4 worldMatrix{ 1.0f };
		glm::vec3 localBoundsMin{ 0.0f };
		glm::vec3 localBoundsMax{ 0.0f };
	};
}
