#pragma once

#include "engine/EngineSubsystem.h"

#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace GLengine
{
	struct EngineContext;
	struct EngineDesc;
	struct EngineLifecycleSnapshot;
	struct PreparedWorld;
	class EngineSubsystem;
	class World;

	class Engine
	{
	public:
		Engine();
		~Engine();

		Engine(const Engine&) = delete;
		Engine& operator=(const Engine&) = delete;

		bool initialize(const EngineDesc& desc);
		void tick(float deltaSeconds);
		void shutdown();

		bool isInitialized() const;
		EngineContext& getContext();
		const EngineContext& getContext() const;
		int getTickCount() const;
		EngineLifecycleSnapshot captureLifecycleSnapshot() const;

		World& createWorld(std::string name = "Untitled World");
		World* getActiveWorld() const;

		// Explicit alias used by the editor reload transaction (design 02 §9.1):
		// the tick source is always the adopted world, never a caller-held pointer.
		World* activeWorld() const { return mActiveWorld.get(); }

		// Commit zone of the two-zone reload (02 §9.1 B): adopts the prepared
		// world and hands the previous world back to the caller for its endPlay.
		// noexcept: the operation is a unique_ptr swap, it cannot fail.
		void adoptPreparedWorld(PreparedWorld&& prepared) noexcept;

		template <class T, class... Args>
		T& addSubsystem(Args&&... args)
		{
			static_assert(std::is_base_of_v<EngineSubsystem, T>, "T must derive from EngineSubsystem.");

			auto subsystem = std::make_unique<T>(std::forward<Args>(args)...);
			T& subsystemRef = *subsystem;
			mSubsystems.push_back(std::move(subsystem));
			if (mInitialized)
			{
				initializeSubsystemIfNeeded(subsystemRef);
			}
			return subsystemRef;
		}

	private:
		void initializeSubsystemIfNeeded(EngineSubsystem& subsystem);

		std::unique_ptr<EngineContext> mContext{};
		std::unique_ptr<World> mActiveWorld{ nullptr };
		std::vector<std::unique_ptr<EngineSubsystem>> mSubsystems{};
		int mTickCount{ 0 };
		bool mInitialized{ false };
	};
}
