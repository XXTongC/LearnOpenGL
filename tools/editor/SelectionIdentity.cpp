#include "tools/editor/SelectionIdentity.h"

#include <algorithm>

namespace
{
	bool sameBytes(const std::string& left, const std::string& right)
	{
		if (left.size() != right.size())
		{
			return false;
		}
		for (std::size_t index = 0; index < left.size(); ++index)
		{
			if (left[index] != right[index])
			{
				return false;
			}
		}
		return true;
	}

	int compareBytes(const std::string& left, const std::string& right)
	{
		const std::size_t common = std::min(left.size(), right.size());
		for (std::size_t index = 0; index < common; ++index)
		{
			const unsigned char l = static_cast<unsigned char>(left[index]);
			const unsigned char r = static_cast<unsigned char>(right[index]);
			if (l != r)
			{
				return l < r ? -1 : 1;
			}
		}
		if (left.size() == right.size())
		{
			return 0;
		}
		return left.size() < right.size() ? -1 : 1;
	}

	bool sameSequenceIdentity(
		const std::vector<GL_EDITOR::SelectionKey>& left,
		const std::vector<GL_EDITOR::SelectionKey>& right)
	{
		if (left.size() != right.size())
		{
			return false;
		}
		for (std::size_t index = 0; index < left.size(); ++index)
		{
			if (!GL_EDITOR::sameSelectionIdentity(left[index], right[index]))
			{
				return false;
			}
		}
		return true;
	}
}

namespace GL_EDITOR
{
	bool sameSelectionIdentity(const SelectionKey& left, const SelectionKey& right)
	{
		return left.domain == right.domain
			&& left.kind == right.kind
			&& left.documentGeneration == right.documentGeneration
			&& left.docId == right.docId
			&& left.serialId == right.serialId
			&& left.hasInstance == right.hasInstance
			&& left.stableInstanceIndex == right.stableInstanceIndex
			&& left.instanceSetEpoch == right.instanceSetEpoch
			&& sameBytes(left.nameSpace, right.nameSpace)
			&& sameBytes(left.persistentId, right.persistentId);
	}

	bool canonicalLess(const SelectionKey& left, const SelectionKey& right)
	{
		if (left.domain != right.domain)
		{
			return static_cast<int>(left.domain) < static_cast<int>(right.domain);
		}
		if (left.kind != right.kind)
		{
			return static_cast<int>(left.kind) < static_cast<int>(right.kind);
		}
		if (left.documentGeneration != right.documentGeneration)
		{
			return left.documentGeneration < right.documentGeneration;
		}
		const int namespaceOrder = compareBytes(left.nameSpace, right.nameSpace);
		if (namespaceOrder != 0)
		{
			return namespaceOrder < 0;
		}
		if (left.docId != right.docId)
		{
			return left.docId < right.docId;
		}
		if (left.serialId != right.serialId)
		{
			return left.serialId < right.serialId;
		}
		const int persistentOrder = compareBytes(left.persistentId, right.persistentId);
		if (persistentOrder != 0)
		{
			return persistentOrder < 0;
		}
		if (left.hasInstance != right.hasInstance)
		{
			return !left.hasInstance;
		}
		if (left.instanceSetEpoch != right.instanceSetEpoch)
		{
			return left.instanceSetEpoch < right.instanceSetEpoch;
		}
		return left.stableInstanceIndex < right.stableInstanceIndex;
	}

	const SelectionKey* SelectionSnapshot::primary() const
	{
		return orderedKeys.empty() ? nullptr : &orderedKeys.back();
	}

	bool SelectionSnapshot::contains(const SelectionKey& key) const
	{
		return indexOf(key) >= 0;
	}

	int SelectionSnapshot::indexOf(const SelectionKey& key) const
	{
		for (std::size_t index = 0; index < orderedKeys.size(); ++index)
		{
			if (sameSelectionIdentity(orderedKeys[index], key))
			{
				return static_cast<int>(index);
			}
		}
		return -1;
	}

	SelectionSetModel::SelectionSetModel(std::uint64_t initialGeneration)
		: mGeneration(initialGeneration == 0 ? 1 : initialGeneration)
	{
		refreshSnapshot();
	}

	const SelectionSnapshot& SelectionSetModel::snapshot() const
	{
		if (mSnapshotDirty)
		{
			refreshSnapshot();
		}
		return mSnapshot;
	}

	bool SelectionSetModel::apply(const SelectionIntent& intent, const SelectionResolver& resolver)
	{
		// A stale intent (minted in another document generation) is dropped
		// whole: it must not clear or mutate the current selection.
		if (intent.generation != mGeneration)
		{
			return false;
		}

		std::vector<SelectionKey> next = mOrdered;
		switch (intent.operation)
		{
		case SelectionOperation::Clear:
			next.clear();
			break;

		case SelectionOperation::Replace:
			if (!intent.key.has_value())
			{
				return false;
			}
			if (!resolver.resolve(*intent.key, mGeneration).hit())
			{
				return false;
			}
			next.clear();
			next.push_back(*intent.key);
			break;

		case SelectionOperation::Toggle:
			if (!intent.key.has_value())
			{
				return false;
			}
			{
				const int existing = snapshot().indexOf(*intent.key);
				if (existing >= 0)
				{
					next.erase(next.begin() + existing);
					break;
				}
			}
			if (!resolver.resolve(*intent.key, mGeneration).hit())
			{
				return false;
			}
			next.push_back(*intent.key);
			break;

		case SelectionOperation::Prune:
			if (!intent.key.has_value())
			{
				return false;
			}
			{
				const int existing = snapshot().indexOf(*intent.key);
				if (existing >= 0)
				{
					next.erase(next.begin() + existing);
				}
			}
			break;
		}

		return commitKeys(std::move(next), intent.source);
	}

	bool SelectionSetModel::commitKeys(std::vector<SelectionKey> next, SelectionSource source)
	{
		if (sameSequenceIdentity(next, mOrdered))
		{
			// Identity set unchanged. Only display labels may have changed; that
			// is not a selection change and must not bump the version or notify.
			for (std::size_t index = 0; index < next.size() && index < mOrdered.size(); ++index)
			{
				mOrdered[index].label = next[index].label;
			}
			return false;
		}

		if (!mPendingChange)
		{
			mPendingBefore = mOrdered;
			mPendingSource = source;
		}
		mOrdered = std::move(next);
		mSelectionVersion += 1;
		mSnapshotDirty = true;
		mPendingChange = true;

		if (mBatchDepth == 0)
		{
			publish();
		}
		return true;
	}

	void SelectionSetModel::beginBatch()
	{
		mBatchDepth += 1;
	}

	void SelectionSetModel::endBatch()
	{
		if (mBatchDepth == 0)
		{
			return;
		}
		mBatchDepth -= 1;
		if (mBatchDepth == 0 && mPendingChange)
		{
			// Net-zero batch: the identity set ended where it started, so no
			// version bump and no notification are published.
			if (sameSequenceIdentity(mPendingBefore, mOrdered))
			{
				mPendingChange = false;
				mPendingBefore.clear();
				return;
			}
			publish();
		}
	}

	bool SelectionSetModel::setGeneration(std::uint64_t generation, SelectionSource source)
	{
		const std::uint64_t normalized = generation == 0 ? 1 : generation;
		if (normalized == mGeneration)
		{
			return false;
		}

		mPendingBefore = mOrdered;
		mPendingSource = source;
		mGeneration = normalized;
		mOrdered.clear();
		mSelectionVersion += 1;
		mSnapshotDirty = true;
		mPendingChange = true;
		publish();
		return true;
	}

	std::size_t SelectionSetModel::removeStale(std::uint64_t generation)
	{
		std::vector<SelectionKey> next{};
		next.reserve(mOrdered.size());
		for (const SelectionKey& key : mOrdered)
		{
			if (key.documentGeneration == generation)
			{
				next.push_back(key);
			}
		}
		if (next.size() == mOrdered.size())
		{
			return 0;
		}
		const std::size_t removed = mOrdered.size() - next.size();
		std::vector<SelectionKey> before = mOrdered;
		mOrdered = std::move(next);
		mSelectionVersion += 1;
		mSnapshotDirty = true;
		mPendingBefore = std::move(before);
		mPendingSource = SelectionSource::Reload;
		mPendingChange = true;
		if (mBatchDepth == 0)
		{
			publish();
		}
		return removed;
	}

	int SelectionSetModel::addChangeListener(Listener listener)
	{
		const int id = mNextListenerId++;
		mListeners.emplace_back(id, std::move(listener));
		return id;
	}

	void SelectionSetModel::removeChangeListener(int listenerId)
	{
		mListeners.erase(
			std::remove_if(
				mListeners.begin(),
				mListeners.end(),
				[listenerId](const std::pair<int, Listener>& entry) { return entry.first == listenerId; }),
			mListeners.end());
	}

	void SelectionSetModel::publish()
	{
		if (!mPendingChange)
		{
			return;
		}
		const std::vector<SelectionKey> before = mPendingBefore;
		mPendingBefore.clear();
		mPendingChange = false;

		SelectionChanged changed{};
		changed.version = mSelectionVersion;
		changed.source = mPendingSource;
		changed.primaryBefore = before.empty() ? std::nullopt : std::optional<SelectionKey>(before.back());
		changed.primaryAfter = mOrdered.empty() ? std::nullopt : std::optional<SelectionKey>(mOrdered.back());

		for (const SelectionKey& key : before)
		{
			if (snapshot().indexOf(key) < 0)
			{
				changed.removed.push_back(key);
			}
		}
		for (const SelectionKey& key : mOrdered)
		{
			bool existed = false;
			for (const SelectionKey& old : before)
			{
				if (sameSelectionIdentity(old, key))
				{
					existed = true;
					break;
				}
			}
			if (!existed)
			{
				changed.added.push_back(key);
			}
		}

		mNotificationCount += 1;
		// Listeners may request new changes; iterate over a copy and let the
		// outer apply path publish any resulting change after we return.
		const std::vector<std::pair<int, Listener>> listeners = mListeners;
		for (const auto& entry : listeners)
		{
			if (entry.second)
			{
				entry.second(changed);
			}
		}
	}

	void SelectionSetModel::refreshSnapshot() const
	{
		mSnapshot.selectionVersion = mSelectionVersion;
		mSnapshot.documentGeneration = mGeneration;
		mSnapshot.orderedKeys = mOrdered;
		mSnapshotDirty = false;
	}
}
