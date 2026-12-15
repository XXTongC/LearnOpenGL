#ifndef GL_EDITOR_OBJECT_SELECTION_MODEL_H
#define GL_EDITOR_OBJECT_SELECTION_MODEL_H

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "SelectionIdentity.h"

namespace GLframework
{
	class Object;
}

namespace GL_EDITOR
{
	struct EditorPickResult;

	// F5-4b: what a viewport click did to the ordered selection (design 2.1 /
	// S08-S10, S16).
	enum class ViewportPickEffect
	{
		None,
		Replaced,
		Toggled,
		Cleared,
		Kept,
	};

	// F5-2 (S2 of edit/selection-design.md): panel-facing object selection.
	//
	// The scene panels (hierarchy, inspector, asset browser) used to keep a
	// single weak pointer in SelectionContext. This adapter makes
	// GL_EDITOR::SelectionSetModel the single source of truth for the ordered
	// object selection while keeping the panel API small: the panels keep
	// reading "the selected object", only the identity, order and primary
	// rules now come from the shared model.
	//
	// The picker and panel model share Object's session serial. History only
	// retains weak references and cannot revive an object at a reused address.
	class ObjectSelectionModel
	{
	public:
		using Object = std::shared_ptr<GLframework::Object>;
		using Listener = SelectionSetModel::Listener;

		explicit ObjectSelectionModel(std::uint64_t initialGeneration = 1);

		std::uint64_t generation() const { return mSet.generation(); }
		std::uint64_t selectionVersion() const { return mSet.snapshot().selectionVersion; }
		std::size_t selectionCount() const { return mSet.selectionCount(); }
		const SelectionSnapshot& snapshot() const { return mSet.snapshot(); }

		// New/open/reload: drop every object selected in the old document.
		bool setGeneration(std::uint64_t generation, SelectionSource source = SelectionSource::Reload);

		// Panel click: replace the selection with one object (S01 convergence).
		bool selectObject(const Object& object, SelectionSource source = SelectionSource::Hierarchy);

		// Panel Ctrl+click / Ctrl+Space: add or remove one object; removing the
		// primary promotes the new last item, removing the last item empties.
		bool toggleObject(const Object& object, SelectionSource source = SelectionSource::Hierarchy);

		bool removeObject(const Object& object, SelectionSource source = SelectionSource::Script);

		bool selectObjects(const std::vector<Object>& objects, bool toggle, SelectionSource source);
		bool navigate(bool forward);
		bool canNavigate(bool forward) const { return !(forward ? mForward : mBack).empty(); }
		void clearHistory();

		// F5-4b: apply a viewport pick result to the selection.
		//  - Hit  -> replace with the picked object; with Ctrl -> toggle it.
		//  - Miss -> plain click clears the selection; with Ctrl it keeps it.
		//  - Invalid / Stale -> never clears or changes the selection (S16).
		// Returns what happened so the caller can report it.
		ViewportPickEffect applyViewportPick(
			const EditorPickResult& result,
			const Object& pickedObject,
			bool ctrl,
			SelectionSource source = SelectionSource::Viewport
		);

		// Selecting a non-object target (camera / actor / component / asset)
		// drops the object selection so the panels never show two kinds at once.
		bool clear(SelectionSource source = SelectionSource::Script);

		// True when the object is part of the ordered selection.
		bool contains(const Object& object) const;

		// Primary (last) selected object, or null.
		Object primaryObject() const;

		// Ordered selection, primary last; dead weak targets are skipped.
		std::vector<Object> orderedObjects() const;
		std::size_t pruneExpired();

		int addChangeListener(Listener listener) { return mSet.addChangeListener(std::move(listener)); }
		void removeChangeListener(int listenerId) { mSet.removeChangeListener(listenerId); }

	private:
		class Resolver final : public SelectionResolver
		{
		public:
			explicit Resolver(const ObjectSelectionModel& owner) : mOwner(owner) {}
			ResolveResult resolve(const SelectionKey& key, std::uint64_t currentGeneration) const override;

		private:
			const ObjectSelectionModel& mOwner;
		};

		SelectionKey makeKey(const Object& object) const;
		Object resolveKey(const SelectionKey& key) const;
		Object makeObject(const Object& object);
		struct HistoryTarget
		{
			std::weak_ptr<GLframework::Object> object;
			bool attached{ false };
		};
		using HistoryEntry = std::vector<HistoryTarget>;
		HistoryEntry captureHistory() const;
		bool applyIntent(const SelectionIntent& intent);
		void remember(HistoryEntry before);
		std::vector<HistoryEntry> mBack, mForward;

		SelectionSetModel mSet{};
		mutable Resolver mResolver{ *this };
		std::unordered_map<std::uint64_t, std::weak_ptr<GLframework::Object>> mObjects{};
	};
}

#endif
