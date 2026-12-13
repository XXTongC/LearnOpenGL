#pragma once

#include <memory>
#include <string>
#include <utility>

namespace GLengine
{
	class World;

	// Staging container for an editor document reload (design 02 §9.1).
	//
	// The preparation zone fills `world` (a temporary World that the Engine does
	// not own yet) and hands the container to Engine::adoptPreparedWorld(). The
	// commit zone is a noexcept swap: the Engine takes `world` and returns the
	// previously active World in `previousWorld` so the caller can run endPlay on
	// it after the (non-failing) commit, without ever leaving the context with a
	// half-adopted world.
	struct PreparedWorld
	{
		std::unique_ptr<World> world{};
		std::unique_ptr<World> previousWorld{};
		std::string name{};
		bool adopted{ false };
	};
}
