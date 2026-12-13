#pragma once

#include <cstdint>

namespace GL_EDITOR
{
	// F2-4: the document generation is the identity of one document revision
	// (new / open / reload commit). Selection handles and command targets that
	// were minted in an earlier generation must never resolve against the
	// current one, even when they happen to point at a still-live object.
	using DocumentGeneration = std::uint64_t;

	// 0 is reserved for "no document yet"; the first real generation is 1.
	inline constexpr DocumentGeneration kInitialDocumentGeneration = 1;

	// Protocol: prepare reload -> next = current + 1; only a committed reload
	// adopts `next`. A failed reload keeps the old generation (and therefore
	// the old handles) valid.
	inline DocumentGeneration nextDocumentGeneration(DocumentGeneration current)
	{
		return current == 0 ? kInitialDocumentGeneration : current + 1;
	}

	// Monotonic allocator used by EditorDocument / reload transactions. It is
	// the only place that hands out generations, so ordering stays trivial.
	class DocumentGenerationTracker
	{
	public:
		explicit DocumentGenerationTracker(DocumentGeneration initial = kInitialDocumentGeneration)
			: mCurrent(initial == 0 ? kInitialDocumentGeneration : initial)
		{
		}

		DocumentGeneration current() const
		{
			return mCurrent;
		}

		DocumentGeneration advance()
		{
			mCurrent = nextDocumentGeneration(mCurrent);
			return mCurrent;
		}

	private:
		DocumentGeneration mCurrent{ kInitialDocumentGeneration };
	};

	// F2-2 wiring: the reload transaction and the editor both read the same
	// process-wide generation source, so a committed reload invalidates every
	// handle minted before it even when the editor state is created later.
	inline DocumentGeneration& sharedDocumentGeneration()
	{
		static DocumentGeneration generation = kInitialDocumentGeneration;
		return generation;
	}

	inline DocumentGeneration advanceSharedDocumentGeneration()
	{
		DocumentGeneration& generation = sharedDocumentGeneration();
		generation = nextDocumentGeneration(generation);
		return generation;
	}
}
