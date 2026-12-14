#include "ObjectSelectionModel.h"

#include "EditorPicking.h"

#include <algorithm>

#include "../framework/object.h"

namespace
{
	std::uint64_t objectSerial(const std::shared_ptr<GLframework::Object>& object)
	{
		return object ? static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(object.get())) : 0u;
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
		const bool changed = mSet.setGeneration(generation, source);
		// Objects selected in the old document are dropped with the keys.
		for (auto it = mObjects.begin(); it != mObjects.end();)
		{
			if (it->second.expired())
			{
				it = mObjects.erase(it);
			}
			else
			{
				++it;
			}
		}
		return changed;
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
		return mSet.apply(intent, mResolver);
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
		return mSet.apply(intent, mResolver);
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
		return mSet.apply(intent, mResolver);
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
