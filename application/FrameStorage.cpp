#include "FrameStorage.h"
#undef APIENTRY
#include <windows.h>
#include <cstdlib>
#include <malloc.h>
#ifdef DSH_T23_PROBE
namespace T23 { void add(void*, size_t); void remove(void*); }
#endif

namespace
{
	// Existing proxy types use ordinary STL allocators. Only new calls inside
	// a GT freeze are charged. Deletion can be on either thread, after scope
	// exit. Never inspect memory before an unrelated pointer (CRT/DLL users).
	using namespace GL_RUNTIME::FrameStorage;
	struct Entry { void* ptr; Account* owner; size_t bytes; Entry* next; };
	struct Bucket { SRWLOCK lock; std::atomic<Entry*> head; };
	constinit Bucket buckets[16384]{};
	Bucket& bucket(void* p)
	{
		return buckets[((reinterpret_cast<size_t>(p) >> 4) * 2654435761u >> 18) & 16383];
	}

	void* allocate(size_t n, size_t alignment)
	{
		auto* owner = current;
		const auto bytes = n ? n : 1;
		if (owner && bytes > limit - owner->live.load()) throw Full{};
		void* p = alignment ? _aligned_malloc(bytes, alignment) : std::malloc(bytes);
		if (!p) throw std::bad_alloc{};
		if (owner)
		{
			auto* entry = static_cast<Entry*>(std::malloc(sizeof(Entry)));
			if (!entry)
			{
				if (alignment) _aligned_free(p); else std::free(p);
				throw std::bad_alloc{};
			}
			const auto live = owner->live.fetch_add(bytes) + bytes;
			if (live > owner->peak) owner->peak = live;
			auto& b = bucket(p);
			AcquireSRWLockExclusive(&b.lock);
			*entry = { p, owner, bytes, b.head.load() };
			b.head.store(entry);
			ReleaseSRWLockExclusive(&b.lock);
		}
#ifdef DSH_T23_PROBE
		T23::add(p, bytes);
#endif
		return p;
	}
	void release(void* p, bool aligned) noexcept
	{
		if (!p) return;
#ifdef DSH_T23_PROBE
		T23::remove(p);
#endif
		auto& b = bucket(p);
		if (b.head.load())
		{
			AcquireSRWLockExclusive(&b.lock);
			Entry* prev{};
			auto* entry = b.head.load();
			while (entry && entry->ptr != p) { prev = entry; entry = entry->next; }
			if (entry)
			{
				if (prev) prev->next = entry->next;
				else b.head.store(entry->next);
				entry->owner->live.fetch_sub(entry->bytes);
			}
			ReleaseSRWLockExclusive(&b.lock);
			std::free(entry);
		}
		if (aligned) _aligned_free(p); else std::free(p);
	}
}

void* operator new(size_t n) { return allocate(n, 0); }
void* operator new[](size_t n) { return allocate(n, 0); }
void operator delete(void* p) noexcept { release(p, false); }
void operator delete[](void* p) noexcept { release(p, false); }
void operator delete(void* p, size_t) noexcept { release(p, false); }
void operator delete[](void* p, size_t) noexcept { release(p, false); }
void* operator new(size_t n, std::align_val_t a) { return allocate(n, size_t(a)); }
void* operator new[](size_t n, std::align_val_t a) { return allocate(n, size_t(a)); }
void operator delete(void* p, std::align_val_t) noexcept { release(p, true); }
void operator delete[](void* p, std::align_val_t) noexcept { release(p, true); }
void operator delete(void* p, size_t, std::align_val_t) noexcept { release(p, true); }
void operator delete[](void* p, size_t, std::align_val_t) noexcept { release(p, true); }
