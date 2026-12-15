#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace GL_EDITOR
{
	// F5-1 (S1): identity base for the editor selection model. The normative
	// behaviour lives in edit/selection-design.md (v1.0); this header only
	// encodes the engineering contract:
	//  - a SelectionKey is stable identity, never a pointer; label is display
	//    data and must not participate in equality/hash/ordering;
	//  - a document namespace is part of identity (two namespaces may carry the
	//    same numeric docId);
	//  - an instance key extends its host key with a stable instance index and
	//    the epoch of the instance set it was minted in;
	//  - reads go through SelectionSnapshot, writes only through intents, and
	//    one outer batch publishes at most one SelectionChanged.

	enum class SelectionTargetKind
	{
		Object,
		Actor,
		SceneComponent,
		Light,
		Camera,
		Shadow,
		Asset,
	};

	// The domain separates scene keys from asset browser / debug-only keys so
	// cross-domain toggles cannot mix.
	enum class SelectionDomain
	{
		Scene,
		Asset,
		Debug,
	};

	enum class SelectionOperation
	{
		Replace,
		Toggle,
		Clear,
		Prune,
	};

	enum class SelectionSource
	{
		Viewport,
		Hierarchy,
		AssetBrowser,
		Inspector,
		Reload,
		Script,
	};

	enum class ResolveStatus
	{
		Hit,
		Miss,
		Invalid,
		Stale,
	};

	struct SelectionKey
	{
		SelectionDomain domain{ SelectionDomain::Scene };
		SelectionTargetKind kind{ SelectionTargetKind::Object };
		std::uint64_t documentGeneration{ 1 };
		std::string nameSpace{};
		std::uint64_t docId{ 0 };
		std::string persistentId{};
		std::uint64_t serialId{ 0 };
		bool hasInstance{ false };
		std::uint32_t stableInstanceIndex{ 0 };
		std::uint64_t instanceSetEpoch{ 0 };
		// Display only: ignored by equality, hashing and canonical ordering.
		std::string label{};
	};

	bool sameSelectionIdentity(const SelectionKey& left, const SelectionKey& right);
	bool canonicalLess(const SelectionKey& left, const SelectionKey& right);

	struct SelectionSnapshot
	{
		std::uint64_t selectionVersion{ 0 };
		std::uint64_t documentGeneration{ 1 };
		std::vector<SelectionKey> orderedKeys{};

		bool empty() const { return orderedKeys.empty(); }
		std::size_t size() const { return orderedKeys.size(); }
		const SelectionKey* primary() const;
		bool contains(const SelectionKey& key) const;
		int indexOf(const SelectionKey& key) const;
	};

	struct SelectionIntent
	{
		SelectionOperation operation{ SelectionOperation::Replace };
		SelectionSource source{ SelectionSource::Script };
		std::uint64_t eventSerial{ 0 };
		std::uint64_t generation{ 1 };
		std::optional<SelectionKey> key{};
	};

	struct SelectionChanged
	{
		std::uint64_t version{ 0 };
		SelectionSource source{ SelectionSource::Script };
		std::vector<SelectionKey> added{};
		std::vector<SelectionKey> removed{};
		std::optional<SelectionKey> primaryBefore{};
		std::optional<SelectionKey> primaryAfter{};
	};

	struct ResolveResult
	{
		ResolveStatus status{ ResolveStatus::Miss };
		std::string reason{};
		bool hit() const { return status == ResolveStatus::Hit; }
		// Invalid / Stale must never be treated as an empty click: they keep the
		// current selection untouched.
		bool keepsSelection() const
		{
			return status == ResolveStatus::Miss
				|| status == ResolveStatus::Invalid
				|| status == ResolveStatus::Stale;
		}
	};

	class SelectionResolver
	{
	public:
		virtual ~SelectionResolver() = default;
		virtual ResolveResult resolve(const SelectionKey& key, std::uint64_t currentGeneration) const = 0;
	};

	class SelectionSetModel
	{
	public:
		using Listener = std::function<void(const SelectionChanged&)>;

		explicit SelectionSetModel(std::uint64_t initialGeneration = 1);

		std::uint64_t generation() const { return mGeneration; }
		const SelectionSnapshot& snapshot() const;
		std::size_t selectionCount() const { return mOrdered.size(); }

		// Applies one intent. Returns true when the ordered identity set changed
		// (the listener is invoked at the end of the outer batch).
		bool apply(const SelectionIntent& intent, const SelectionResolver& resolver);

		void beginBatch();
		void endBatch();

		// Commit path: new/open/reload adopted a new generation. Clears selection
		// and publishes one change carrying the new generation.
		bool setGeneration(std::uint64_t generation, SelectionSource source);

		// Drops keys minted in another generation; returns the number dropped.
		std::size_t removeStale(std::uint64_t generation);

		int addChangeListener(Listener listener);
		void removeChangeListener(int listenerId);

		std::size_t notificationCount() const { return mNotificationCount; }

	private:
		// ObjectSelectionModel assembles validated unique sets for box picks
		// and history so one gesture advances the version exactly once.
		friend class ObjectSelectionModel;
		void clearInternal(std::vector<SelectionKey>& keys) const;
		bool commitKeys(std::vector<SelectionKey> next, SelectionSource source);
		void publish();
		void refreshSnapshot() const;

		std::uint64_t mGeneration{ 1 };
		std::vector<SelectionKey> mOrdered{};
		mutable SelectionSnapshot mSnapshot{};
		mutable bool mSnapshotDirty{ true };
		std::uint64_t mSelectionVersion{ 0 };

		int mBatchDepth{ 0 };
		bool mPendingChange{ false };
		SelectionSource mPendingSource{ SelectionSource::Script };
		std::vector<SelectionKey> mPendingBefore{};

		std::vector<std::pair<int, Listener>> mListeners{};
		int mNextListenerId{ 1 };
		std::size_t mNotificationCount{ 0 };
	};
}
