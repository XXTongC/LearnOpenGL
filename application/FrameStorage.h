#pragma once
#include <atomic>
#include <cstddef>
#include <new>

namespace GL_RUNTIME::FrameStorage
{
	constexpr size_t limit = 16u << 20;
	struct Full : std::bad_alloc {};
	struct Account
	{
		std::atomic<size_t> live{};
		size_t peak{}; // single writer (GT)
	};
	inline Account slots[2]{};
	inline thread_local Account* current{};
	struct Scope
	{
		Account* saved = current;
		explicit Scope(Account* slot) { current = slot; }
		~Scope() { current = saved; }
		Scope(const Scope&) = delete;
	};
}
