#include "ObjectSelectionModel.h"

#include "EditorPicking.h"

#include <algorithm>
#include <unordered_set>

#include "../framework/object.h"

namespace
{
	std::uint64_t objectSerial(const std::shared_ptr<GLframework::Object>& object)
	{
		return object ? object->getSerialId() : 0u;
	}
}

namespace GL_EDITOR
{
	ObjectSelectionModel::ObjectSelectionModel(std::uint64_t initialGeneration)
		: mSet(initialGeneration == 0u ? 1u : initialGeneration)
	{
	}

	bool ObjectSelectionModel::setGeneration(std::uint64_t generation, SelectionSource source)
	{
		if ((generation == 0 ? 1 : generation) == mSet.generation()) return false;
		clearHistory();
		mObjects.clear();
		return mSet.setGeneration(generation, source);
	}

	SelectionKey ObjectSelectionModel::makeKey(const Object& object) const
	{
		SelectionKey key{};
		key.domain = SelectionDomain::Scene;
		key.kind = SelectionTargetKind::Object;
		key.documentGeneration = mSet.generation();
		key.nameSpace = "primary";
		key.serialId = objectSerial(object);
		return key;
	}

	ObjectSelectionModel::Object ObjectSelectionModel::resolveKey(const SelectionKey& key) const
	{
		const auto it = mObjects.find(key.serialId);
		if (it == mObjects.end())
		{
			return nullptr;
		}
		return it->second.lock();
	}

	ObjectSelectionModel::Object ObjectSelectionModel::makeObject(const Object& object)
	{
		if (object)
		{
			mObjects[objectSerial(object)] = object;
		}
		return object;
	}

	ResolveResult ObjectSelectionModel::Resolver::resolve(const SelectionKey& key, std::uint64_t currentGeneration) const
	{
		ResolveResult result{};
		if (key.documentGeneration != currentGeneration)
		{
			result.status = ResolveStatus::Stale;
			result.reason = "selection minted in another document generation";
			return result;
		}
		const auto it = mOwner.mObjects.find(key.serialId);
		if (it == mOwner.mObjects.end())
		{
			result.status = ResolveStatus::Miss;
			result.reason = "object is not registered with the selection model";
			return result;
		}
		if (it->second.expired())
		{
			result.status = ResolveStatus::Invalid;
			result.reason = "selected object was destroyed";
			return result;
		}
		result.status = ResolveStatus::Hit;
		return result;
	}

	ObjectSelectionModel::HistoryEntry ObjectSelectionModel::captureHistory() const
	{
		HistoryEntry entry;
		entry.reserve(selectionCount());
		for (const auto& key : snapshot().orderedKeys)
		{
			const auto object = resolveKey(key);
			entry.push_back({ object, object && object->getParent() });
		}
		return entry;
	}

	void ObjectSelectionModel::clearHistory()
	{
		mBack.clear();
		mForward.clear();
	}

	void ObjectSelectionModel::remember(HistoryEntry before)
	{
		constexpr std::size_t maxHistory = 32;
		if (mBack.size() >= maxHistory) mBack.erase(mBack.begin());
		mBack.push_back(std::move(before));
		mForward.clear();
	}

	bool ObjectSelectionModel::applyIntent(const SelectionIntent& intent)
	{
		auto before = captureHistory();
		if (!mSet.apply(intent, mResolver)) return false;
		remember(std::move(before));
		return true;
	}

	bool ObjectSelectionModel::selectObjects(const std::vector<Object>& objects, bool toggle, SelectionSource source)
	{
		std::vector<SelectionKey> keys;
		std::unordered_set<std::uint64_t> hit;
		for (const auto& object : objects)
		{
			if (!object) return false;
			hit.insert(objectSerial(object));
		}
		if (toggle)
		{
			for (const auto& key : snapshot().orderedKeys)
				if (!hit.erase(key.serialId) && resolveKey(key)) keys.push_back(key);
		}
		for (const auto& object : objects)
			if (hit.erase(objectSerial(object))) keys.push_back(makeKey(makeObject(object)));

		auto before = captureHistory();
		if (!mSet.commitKeys(std::move(keys), source)) return false;
		remember(std::move(before));
		return true;
	}

	bool ObjectSelectionModel::navigate(bool forward)
	{
		auto& from = forward ? mForward : mBack;
		auto& to = forward ? mBack : mForward;
		while (!from.empty())
		{
			auto entry = std::move(from.back());
			from.pop_back();
			std::vector<SelectionKey> keys;
			for (const auto& target : entry)
			{
				const auto object = target.object.lock();
				if (object && (!target.attached || object->getParent()))
					keys.push_back(makeKey(makeObject(object)));
			}
			if (keys.empty() && !entry.empty()) continue;
			auto before = captureHistory();
			if (!mSet.commitKeys(std::move(keys), SelectionSource::Hierarchy)) continue;
			to.push_back(std::move(before));
			return true;
		}
		return false;
	}

	bool ObjectSelectionModel::selectObject(const Object& object, SelectionSource source)
	{
		if (!object)
		{
			return false;
		}
		makeObject(object);
		SelectionIntent intent{};
		intent.operation = SelectionOperation::Replace;
		intent.source = source;
		intent.generation = mSet.generation();
		intent.key = makeKey(object);
		return applyIntent(intent);
	}

	bool ObjectSelectionModel::toggleObject(const Object& object, SelectionSource source)
	{
		if (!object)
		{
			return false;
		}
		makeObject(object);
		SelectionIntent intent{};
		intent.operation = SelectionOperation::Toggle;
		intent.source = source;
		intent.generation = mSet.generation();
		intent.key = makeKey(object);
		return applyIntent(intent);
	}

	bool ObjectSelectionModel::removeObject(const Object& object, SelectionSource source)
	{
		if (!object)
		{
			return false;
		}
		SelectionIntent intent{};
		intent.operation = SelectionOperation::Prune;
		intent.source = source;
		intent.generation = mSet.generation();
		intent.key = makeKey(object);
		return mSet.apply(intent, mResolver);
	}

	ViewportPickEffect ObjectSelectionModel::applyViewportPick(
		const EditorPickResult& result,
		const Object& pickedObject,
		bool ctrl,
		SelectionSource source
	)
	{
		switch (result.status)
		{
		case ResolveStatus::Hit:
			if (!pickedObject)
			{
				// A hit whose object can no longer be resolved must not silently
				// turn into a clear; keep the current selection (S16).
				return ViewportPickEffect::Kept;
			}
			if (ctrl)
			{
				toggleObject(pickedObject, source);
				return ViewportPickEffect::Toggled;
			}
			selectObject(pickedObject, source);
			return ViewportPickEffect::Replaced;
		case ResolveStatus::Miss:
			if (ctrl)
			{
				return ViewportPickEffect::Kept;
			}
			if (selectionCount() == 0)
			{
				return ViewportPickEffect::Kept;
			}
			clear(source);
			return ViewportPickEffect::Cleared;
		case ResolveStatus::Invalid:
		case ResolveStatus::Stale:
		default:
			return ViewportPickEffect::Kept;
		}
	}

	bool ObjectSelectionModel::clear(SelectionSource source)
	{
		if (mSet.selectionCount() == 0u)
		{
			return false;
		}
		SelectionIntent intent{};
		intent.operation = SelectionOperation::Clear;
		intent.source = source;
		intent.generation = mSet.generation();
		return applyIntent(intent);
	}

	bool ObjectSelectionModel::contains(const Object& object) const
	{
		if (!object)
		{
			return false;
		}
		return mSet.snapshot().indexOf(makeKey(object)) >= 0;
	}

	ObjectSelectionModel::Object ObjectSelectionModel::primaryObject() const
	{
		const SelectionKey* primary = mSet.snapshot().primary();
		if (primary == nullptr)
		{
			return nullptr;
		}
		const Object object = resolveKey(*primary);
		if (!object)
		{
			return nullptr;
		}
		return object;
	}

	std::vector<ObjectSelectionModel::Object> ObjectSelectionModel::orderedObjects() const
	{
		std::vector<Object> objects{};
		objects.reserve(mSet.selectionCount());
		for (const SelectionKey& key : mSet.snapshot().orderedKeys)
		{
			if (const Object object = resolveKey(key))
			{
				objects.push_back(object);
			}
		}
		return objects;
	}

	std::size_t ObjectSelectionModel::pruneExpired()
	{
		std::vector<SelectionKey> dead{};
		for (const SelectionKey& key : mSet.snapshot().orderedKeys)
		{
			const auto it = mObjects.find(key.serialId);
			if (it == mObjects.end() || it->second.expired())
			{
				dead.push_back(key);
			}
		}
		if (dead.empty())
		{
			return 0u;
		}
		mSet.beginBatch();
		for (const SelectionKey& key : dead)
		{
			SelectionIntent intent{};
			intent.operation = SelectionOperation::Prune;
			intent.source = SelectionSource::Script;
			intent.generation = mSet.generation();
			intent.key = key;
			mSet.apply(intent, mResolver);
		}
		mSet.endBatch();
		for (const SelectionKey& key : dead)
		{
			mObjects.erase(key.serialId);
		}
		return dead.size();
	}
}
