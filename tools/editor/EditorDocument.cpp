#include "EditorDocument.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <unordered_set>
#include <utility>
#include "EditCommand.h"

namespace GL_EDITOR
{
	namespace
	{
		using GLengine::Serialization::SceneAsset;
		using GLengine::Serialization::SceneAssetCamera;
		using GLengine::Serialization::SceneAssetLight;
		using GLengine::Serialization::SceneAssetObject;

		bool finiteFloat(float value)
		{
			return std::isfinite(value);
		}

		bool finiteVec3(const GLengine::Vector3& value)
		{
			return finiteFloat(value.x) && finiteFloat(value.y) && finiteFloat(value.z);
		}

		// ISS-W05: only rows this build can recreate from the live World are
		// tracked as deleted rows. Verbatim rows of unknown classes stay in the
		// asset and are never recorded or moved.
		bool isSupportedObjectRow(const SceneAssetObject& row)
		{
			return row.className == "Object" || row.className == "Actor"
				|| row.className == "Mesh" || row.className == "MeshActor";
		}

		bool isSupportedLightRow(const SceneAssetLight& row)
		{
			return row.className == "PointLight" || row.className == "DirectionalLight";
		}

		template <typename Row>
		bool containsRowId(const std::vector<Row>& rows, int id)
		{
			for (const Row& row : rows)
			{
				if (row.id == id)
				{
					return true;
				}
			}
			return false;
		}

		template <typename Row>
		std::size_t indexOfRowId(const std::vector<Row>& rows, int id)
		{
			for (std::size_t index = 0; index < rows.size(); ++index)
			{
				if (rows[index].id == id)
				{
					return index;
				}
			}
			return rows.size();
		}

		// Moves the row at `from` so it ends up at `to` (clamped to the last
		// slot). `to` is an index in the post-move array.
		template <typename Row>
		void moveRow(std::vector<Row>& rows, std::size_t from, std::size_t to)
		{
			if (from >= rows.size())
			{
				return;
			}
			if (to >= rows.size())
			{
				to = rows.size() - 1;
			}
			if (from == to)
			{
				return;
			}
			Row row = std::move(rows[from]);
			rows.erase(rows.begin() + static_cast<std::ptrdiff_t>(from));
			rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(to), std::move(row));
		}
	}

	EditorDocument::EditorDocument(EditTransactionLog* transactions, EditCommandStack* commands)
		: mCommands(commands), mTransactions(transactions)
	{
		if (mTransactions != nullptr)
		{
			mSavedDepth = mTransactions->getDepth();
		}
	}

	void EditorDocument::attachTransactions(EditTransactionLog* transactions)
	{
		mTransactions = transactions;
		mSavedDepth = mTransactions != nullptr ? mTransactions->getDepth() : 0;
	}

	void EditorDocument::setRuntimeHooks(Projection project, Adoption adopt, std::function<bool()> preview, Saved saved)
	{
		mProject = std::move(project);
		mAdopt = std::move(adopt);
		mPreview = std::move(preview);
		mSaved = std::move(saved);
	}

	void EditorDocument::setCommittedStateProvider(CommittedStateProvider provider, std::function<bool()> preview)
	{
		mCommittedState = std::move(provider);
		mSessionPreview = std::move(preview);
		mCommittedStatePending = false;
	}

	void EditorDocument::clearCommittedStateProvider()
	{
		mCommittedState = {};
		mSessionPreview = {};
		mCommittedStatePending = false;
	}

	void EditorDocument::invalidateCommittedStateProvider()
	{
		clearCommittedStateProvider();
		mCommittedStatePending = true;
	}

	std::uint64_t EditorDocument::exportStateToken() const
	{
		const std::uint64_t commandRevision = mCommands != nullptr ? mCommands->getStateRevision() : 0;
		const std::uint64_t transactionRevision = mTransactions != nullptr ? mTransactions->getStateRevision() : 0;
		std::uint64_t token = commandRevision * 0x9E3779B97F4A7C15ULL;
		token ^= (transactionRevision + 0x7F4A7C159E3779B9ULL) * 0xC2B2AE3D27D4EB4FULL;
		token ^= mSceneDocument.isDirty() ? 0x94D049BB133111EBULL : 0ULL;
		return token;
	}

	void EditorDocument::clearRemovedRows() const
	{
		mRemovedObjectRows.clear();
		mRemovedLightRows.clear();
	}

	bool EditorDocument::buildProjectedAsset(Asset& out, std::string* error) const
	{
		++mFullExportCount;
		out = sceneAsset();

		// A01 / ISS-W07: in a World-authority session the export baseline is the
		// committed World, not the last formally saved rows. A pending
		// invalidation keeps the old copy byte-identical instead of writing a
		// guessed document asset.
		if (mCommittedStatePending)
		{
			if (error != nullptr)
			{
				*error = "committed-state-unavailable: the committed World state of this session is no longer available";
			}
			return false;
		}

		// Rows that are present in the document asset again (a restored or
		// re-imported row) are no longer deleted rows.
		std::erase_if(mRemovedObjectRows, [&](const RemovedObjectRow& entry)
		{
			return containsRowId(out.objects, entry.row.id);
		});
		std::erase_if(mRemovedLightRows, [&](const RemovedLightRow& entry)
		{
			return containsRowId(out.lights, entry.row.id);
		});

		// ISS-W05: pre-insert the recorded rows in their original index order
		// before projecting. captureWorldTransformsIntoDocument matches existing
		// rows by root persistent id, so a live actor reuses its recorded row
		// (no duplicate row is appended) and the [scene.ids] high-water mark is
		// computed over the recorded ids as well, so a freshly allocated actor
		// can never reuse a deleted id.
		{
			std::vector<const RemovedObjectRow*> ordered;
			ordered.reserve(mRemovedObjectRows.size());
			for (const RemovedObjectRow& entry : mRemovedObjectRows)
			{
				ordered.push_back(&entry);
			}
			std::stable_sort(ordered.begin(), ordered.end(), [](const RemovedObjectRow* left, const RemovedObjectRow* right)
			{
				return left->index < right->index;
			});
			for (const RemovedObjectRow* entry : ordered)
			{
				if (!containsRowId(out.objects, entry->row.id))
				{
					out.objects.push_back(entry->row);
				}
			}
		}
		{
			std::vector<const RemovedLightRow*> ordered;
			ordered.reserve(mRemovedLightRows.size());
			for (const RemovedLightRow& entry : mRemovedLightRows)
			{
				ordered.push_back(&entry);
			}
			std::stable_sort(ordered.begin(), ordered.end(), [](const RemovedLightRow* left, const RemovedLightRow* right)
			{
				return left->index < right->index;
			});
			for (const RemovedLightRow* entry : ordered)
			{
				if (!containsRowId(out.lights, entry->row.id))
				{
					out.lights.push_back(entry->row);
				}
			}
		}

		if (mCommittedState)
		{
			std::string stateError;
			if (!mCommittedState(out, &stateError))
			{
				if (error != nullptr)
				{
					*error = "committed-state-unavailable: " + (stateError.empty() ? std::string("the committed World state could not be read") : stateError);
				}
				return false;
			}
		}
		else if (mProject)
		{
			mProject(out);
		}

		// Record supported baseline rows the projection no longer produced from
		// the live World (the actor was deleted). The baseline is the document's
		// own asset, so verbatim rows are left alone.
		const Asset& baseline = sceneAsset();
		for (std::size_t index = 0; index < baseline.objects.size(); ++index)
		{
			const SceneAssetObject& row = baseline.objects[index];
			if (!isSupportedObjectRow(row) || containsRowId(out.objects, row.id))
			{
				continue;
			}
			const bool recorded = std::any_of(mRemovedObjectRows.begin(), mRemovedObjectRows.end(),
				[&](const RemovedObjectRow& entry) { return entry.row.id == row.id; });
			if (!recorded)
			{
				mRemovedObjectRows.push_back(RemovedObjectRow{ index, row });
			}
		}
		for (std::size_t index = 0; index < baseline.lights.size(); ++index)
		{
			const SceneAssetLight& row = baseline.lights[index];
			if (!isSupportedLightRow(row) || containsRowId(out.lights, row.id))
			{
				continue;
			}
			const bool recorded = std::any_of(mRemovedLightRows.begin(), mRemovedLightRows.end(),
				[&](const RemovedLightRow& entry) { return entry.row.id == row.id; });
			if (!recorded)
			{
				mRemovedLightRows.push_back(RemovedLightRow{ index, row });
			}
		}

		// Put every recorded row that the projection kept back at its recorded
		// index (clamped to the last slot when the array shrank).
		{
			std::vector<RemovedObjectRow> ordered = mRemovedObjectRows;
			std::stable_sort(ordered.begin(), ordered.end(), [](const RemovedObjectRow& left, const RemovedObjectRow& right)
			{
				return left.index < right.index;
			});
			for (const RemovedObjectRow& entry : ordered)
			{
				const std::size_t current = indexOfRowId(out.objects, entry.row.id);
				if (current < out.objects.size())
				{
					moveRow(out.objects, current, entry.index);
				}
			}
		}
		{
			std::vector<RemovedLightRow> ordered = mRemovedLightRows;
			std::stable_sort(ordered.begin(), ordered.end(), [](const RemovedLightRow& left, const RemovedLightRow& right)
			{
				return left.index < right.index;
			});
			for (const RemovedLightRow& entry : ordered)
			{
				const std::size_t current = indexOfRowId(out.lights, entry.row.id);
				if (current < out.lights.size())
				{
					moveRow(out.lights, current, entry.index);
				}
			}
		}
		return true;
	}

	bool EditorDocument::validateExportAsset(const Asset& asset, std::string* error) const
	{
		const auto fail = [&](const std::string& message)
		{
			if (error != nullptr)
			{
				*error = message;
			}
			return false;
		};

		std::unordered_set<int> objectIds;
		std::unordered_set<int> lightIds;
		std::unordered_set<int> cameraIds;
		std::unordered_set<int> geometryIds;
		std::unordered_set<int> materialIds;
		for (const auto& row : asset.geometries)
		{
			if (row.id <= 0 || !geometryIds.insert(row.id).second)
			{
				return fail("export-invalid: geometry row id " + std::to_string(row.id) + " is invalid or duplicated");
			}
		}
		for (const auto& row : asset.materials)
		{
			if (row.id <= 0 || !materialIds.insert(row.id).second)
			{
				return fail("export-invalid: material row id " + std::to_string(row.id) + " is invalid or duplicated");
			}
		}
		for (const auto& row : asset.objects)
		{
			if (row.id <= 0 || !objectIds.insert(row.id).second)
			{
				return fail("export-invalid: object row id " + std::to_string(row.id) + " is invalid or duplicated");
			}
		}
		for (const auto& row : asset.lights)
		{
			if (row.id <= 0 || !lightIds.insert(row.id).second)
			{
				return fail("export-invalid: light row id " + std::to_string(row.id) + " is invalid or duplicated");
			}
		}
		for (const auto& row : asset.cameras)
		{
			if (row.id <= 0 || !cameraIds.insert(row.id).second)
			{
				return fail("export-invalid: camera row id " + std::to_string(row.id) + " is invalid or duplicated");
			}
		}

		std::unordered_set<std::string> actorPersistentIds;
		std::unordered_set<std::string> rootPersistentIds;
		const auto checkIds = [&](const std::string& actorId, const std::string& rootId, const char* kind, int id)
		{
			if (!actorId.empty() && !actorPersistentIds.insert(actorId).second)
			{
				return fail(std::string("export-invalid: duplicate ") + kind + " actor persistent id '" + actorId + "'");
			}
			if (!rootId.empty() && !rootPersistentIds.insert(rootId).second)
			{
				return fail(std::string("export-invalid: duplicate ") + kind + " root persistent id '" + rootId + "'");
			}
			(void)id;
			return true;
		};

		for (const auto& row : asset.objects)
		{
			if (row.parent != 0 && !objectIds.contains(row.parent))
			{
				return fail("export-invalid: object row " + std::to_string(row.id) + " references missing parent " + std::to_string(row.parent));
			}
			if ((row.className == "Mesh" || row.className == "MeshActor") && row.geometry <= 0)
			{
				return fail("export-invalid: mesh row " + std::to_string(row.id) + " requires a geometry binding");
			}
			if (row.geometry != 0 && !geometryIds.contains(row.geometry))
			{
				return fail("export-invalid: object row " + std::to_string(row.id) + " references missing geometry " + std::to_string(row.geometry));
			}
			if (row.material != 0 && !materialIds.contains(row.material))
			{
				return fail("export-invalid: object row " + std::to_string(row.id) + " references missing material " + std::to_string(row.material));
			}
			if (!finiteVec3(row.position) || !finiteVec3(row.rotation) || !finiteVec3(row.scale))
			{
				return fail("export-invalid: object row " + std::to_string(row.id) + " has a non-finite transform");
			}
			if (!checkIds(row.actorPersistentId, row.rootPersistentId, "object", row.id))
			{
				return false;
			}
		}
		for (const auto& row : asset.lights)
		{
			if (row.parent != 0 && !objectIds.contains(row.parent))
			{
				return fail("export-invalid: light row " + std::to_string(row.id) + " references missing parent " + std::to_string(row.parent));
			}
			if (!finiteVec3(row.position) || !finiteVec3(row.rotation) || !finiteVec3(row.color)
				|| !finiteFloat(row.intensity) || !finiteFloat(row.specularIntensity)
				|| !finiteFloat(row.k0) || !finiteFloat(row.k1) || !finiteFloat(row.k2))
			{
				return fail("export-invalid: light row " + std::to_string(row.id) + " has a non-finite field");
			}
			if (!checkIds(row.actorPersistentId, row.rootPersistentId, "light", row.id))
			{
				return false;
			}
		}
		for (const auto& row : asset.cameras)
		{
			if (row.parent != 0 && !objectIds.contains(row.parent))
			{
				return fail("export-invalid: camera row " + std::to_string(row.id) + " references missing parent " + std::to_string(row.parent));
			}
			if (!finiteVec3(row.position) || !finiteVec3(row.up) || !finiteVec3(row.right)
				|| !finiteFloat(row.fov) || !finiteFloat(row.aspect)
				|| !finiteFloat(row.nearClip) || !finiteFloat(row.farClip))
			{
				return fail("export-invalid: camera row " + std::to_string(row.id) + " has a non-finite field");
			}
			if (!checkIds(row.actorPersistentId, row.rootPersistentId, "camera", row.id))
			{
				return false;
			}
		}
		for (const auto& row : asset.components)
		{
			bool ownerFound = false;
			if (row.ownerKind == "object")
			{
				ownerFound = objectIds.contains(row.ownerId);
			}
			else if (row.ownerKind == "light")
			{
				ownerFound = lightIds.contains(row.ownerId);
			}
			else if (row.ownerKind == "camera")
			{
				ownerFound = cameraIds.contains(row.ownerId);
			}
			else
			{
				return fail("export-invalid: component row " + std::to_string(row.index) + " has unknown owner kind '" + row.ownerKind + "'");
			}
			if (!ownerFound)
			{
				return fail("export-invalid: component row " + std::to_string(row.index) + " references missing owner " + row.ownerKind + " " + std::to_string(row.ownerId));
			}
		}

		// [scene.ids] must keep moving forward: a next* mark at or below the
		// largest existing row id would hand out an id that is already in use.
		if (asset.hasIds)
		{
			int maxObjectId = 0;
			int maxLightId = 0;
			int maxCameraId = 0;
			for (const auto& row : asset.objects) maxObjectId = std::max(maxObjectId, row.id);
			for (const auto& row : asset.lights) maxLightId = std::max(maxLightId, row.id);
			for (const auto& row : asset.cameras) maxCameraId = std::max(maxCameraId, row.id);
			const auto checkMark = [&](int declared, int maximum, const char* name)
			{
				if (declared > 0 && maximum > 0 && declared <= maximum)
				{
					return fail(std::string("export-invalid: [scene.ids] ") + name + "=" + std::to_string(declared)
						+ " does not move past the largest existing row id " + std::to_string(maximum));
				}
				return true;
			};
			if (!checkMark(asset.ids.nextObject, maxObjectId, "nextObject")) return false;
			if (!checkMark(asset.ids.nextLight, maxLightId, "nextLight")) return false;
			if (!checkMark(asset.ids.nextCamera, maxCameraId, "nextCamera")) return false;
		}
		return true;
	}

	EditorDocument::Asset EditorDocument::snapshot() const
	{
		Asset result;
		std::string error;
		buildProjectedAsset(result, &error);
		return result;
	}

	bool EditorDocument::exportCommitted(const std::string& targetPath, EditorExportCandidate* out, std::string* error)
	{
		if (error) error->clear();
		if (out == nullptr)
		{
			if (error) *error = "export candidate output is null";
			return false;
		}
		*out = EditorExportCandidate{};
		if (isSolarSample(targetPath))
		{
			if (error) *error = "The Solar System sample is read-only. Use Save As to create a copy.";
			return false;
		}
		if (previewActive())
		{
			if (error) *error = "PreviewActive: finish or cancel the active edit before saving";
			return false;
		}
		if (mSaveQuarantined)
		{
			// A02: a session whose reload finished with warnings is quarantined;
			// writing it out would persist an uncertain state.
			if (error)
			{
				*error = "SaveQuarantined: input is quarantined after a reload warning ("
					+ mSaveQuarantineReason + "); save is blocked until the session is clean";
			}
			return false;
		}
		Asset projected;
		std::string buildError;
		if (!buildProjectedAsset(projected, &buildError))
		{
			if (error) *error = buildError.empty() ? "export failed" : buildError;
			return false;
		}
		if (!validateExportAsset(projected, error))
		{
			return false;
		}
		EditorExportCandidate candidate;
		candidate.asset = std::move(projected);
		candidate.targetPath = targetPath;
		candidate.stateToken = exportStateToken();
		candidate.serial = ++mNextCandidateSerial;
		candidate.targetStamp = GLengine::Serialization::ProjectPaths::fileStamp(targetPath);
		candidate.valid = true;
		mLastExportedSerial = candidate.serial;
		*out = std::move(candidate);
		return true;
	}

	EditorSaveReceipt EditorDocument::commitCandidate(
		const EditorExportCandidate& candidate,
		const std::string& path,
		EditorSaveMode mode,
		std::string* error)
	{
		EditorSaveReceipt receipt{};
		const auto fail = [&](const std::string& message)
		{
			receipt.ok = false;
			receipt.error = message;
			receipt.path = mSceneDocument.path();
			mLastSaveReceipt = receipt;
			if (error != nullptr)
			{
				*error = message;
			}
			return receipt;
		};
		if (error) error->clear();
		if (mSaveQuarantined)
		{
			// A02: same block as exportCommitted, checked again so a stale
			// candidate cannot slip through a direct commitCandidate() call.
			return fail("SaveQuarantined: input is quarantined after a reload warning ("
				+ mSaveQuarantineReason + "); save is blocked until the session is clean");
		}
		if (!candidate.valid || candidate.serial == 0 || candidate.serial != mLastExportedSerial)
		{
			return fail("invalid-candidate: export the document again before committing");
		}
		if (path.empty())
		{
			return fail("save path is empty");
		}
		if (isSolarSample(path)) return fail("The Solar System sample is read-only. Use Save As.");
		if (path != candidate.targetPath)
		{
			return fail("candidate-target-mismatch: candidate was exported for '" + candidate.targetPath + "'");
		}
		if (previewActive())
		{
			return fail("PreviewActive: finish or cancel the active edit before saving");
		}
		if (candidate.stateToken != exportStateToken())
		{
			return fail("stale-state: document changed after the export candidate was produced");
		}

		// A05: a previous save already replaced this target but its read-back
		// failed. Do not overwrite potentially valid new bytes with an automatic
		// retry; the user has to verify the written file first (or choose a
		// different path).
		if (mode != EditorSaveMode::Autosave && mWrittenNotVerified && path == mWrittenNotVerifiedPath)
		{
			(void)fail("verify-pending-write: '" + path + "' was already written by a save whose read-back failed; verify the file before saving again");
			// The target is still in the published-but-unverified state from
			// the earlier attempt; the menu reports that state to the user.
			receipt.published = true;
			receipt.writtenNotVerified = true;
			mLastSaveReceipt = receipt;
			if (error != nullptr)
			{
				*error = receipt.error;
			}
			return receipt;
		}

		// ISS-W05: the file is published first (tmp + replace, refusing when the
		// target stamp moved). Until that succeeds the document keeps its path,
		// save point, dirty flag and asset.
		std::string writeError;
		if (!GLengine::Serialization::ProjectPaths::writeTextAtomicallyIfUnchanged(
			path, candidate.asset.toText(), false, candidate.targetStamp, &writeError))
		{
			return fail(writeError.empty() ? "cannot write '" + path + "'" : writeError);
		}
		// A05: from here on the target file holds the new text; the receipt
		// records that fact even if the read-back below fails.
		receipt.published = true;
		if (mAfterWriteHook)
		{
			mAfterWriteHook(path);
		}

		if (mode == EditorSaveMode::Autosave)
		{
			// Autosave publishes a copy only: no path adoption, no save point, no
			// dirty change, no recent list, no save hook.
			receipt.ok = true;
			receipt.path = path;
			mLastSaveReceipt = receipt;
			if (error) error->clear();
			return receipt;
		}

		// Re-open the written text so the published asset is exactly what a new
		// instance reads back; a failure here leaves the old document state (and
		// its dirty flag) intact while the file on disk already holds the new
		// text, so the next save simply retries.
		GLengine::Serialization::SceneDocument loaded;
		std::string openError;
		if (!loaded.open(path, &openError))
		{
			// A05: the file was replaced but is not readable as a document.
			// Report it explicitly and keep the document state untouched; the
			// target is blocked for further saves until it is verified.
			receipt.ok = false;
			receipt.published = true;
			receipt.writtenNotVerified = true;
			receipt.path = path;
			receipt.error = "published-but-unverified: file was written to '" + path
				+ "' but could not be read back (" + openError
				+ "); verify the file before saving again";
			receipt.warnings.push_back(
				"PublishedButUnverified: '" + path + "' was written but its read-back failed (" + openError + ")");
			mWrittenNotVerified = true;
			mWrittenNotVerifiedPath = path;
			mLastSaveReceipt = receipt;
			if (error != nullptr)
			{
				*error = receipt.error;
			}
			return receipt;
		}
		mWrittenNotVerified = false;
		mWrittenNotVerifiedPath.clear();
		mSceneDocument = std::move(loaded);
		std::erase_if(mRemovedObjectRows, [&](const RemovedObjectRow& entry)
		{
			return containsRowId(mSceneDocument.asset().objects, entry.row.id);
		});
		std::erase_if(mRemovedLightRows, [&](const RemovedLightRow& entry)
		{
			return containsRowId(mSceneDocument.asset().lights, entry.row.id);
		});
		mLastExportedSerial = 0;
		if (mCommands) mCommands->markSaved();
		recordSavePoint();
		addRecentPath(mSceneDocument.path());
		if (mSaved) mSaved(sceneAsset());
		receipt.ok = true;
		receipt.path = mSceneDocument.path();
		mLastSaveReceipt = receipt;
		if (error) error->clear();
		return receipt;
	}

	bool EditorDocument::verifyPendingWrite(std::string* error)
	{
		if (!mWrittenNotVerified)
		{
			if (error != nullptr) error->clear();
			return true;
		}
		GLengine::Serialization::SceneDocument loaded;
		std::string openError;
		if (!loaded.open(mWrittenNotVerifiedPath, &openError))
		{
			if (error != nullptr)
			{
				*error = "verify-pending-write: '" + mWrittenNotVerifiedPath
					+ "' is still not readable (" + openError + ")";
			}
			return false;
		}
		mWrittenNotVerified = false;
		mWrittenNotVerifiedPath.clear();
		if (error != nullptr) error->clear();
		return true;
	}

	bool EditorDocument::replace(GLengine::Serialization::SceneDocument candidate, std::string* error)
	{
		// A02: the visible document session (document rows, undo/redo histories,
		// removed-row ledgers and save bookkeeping) switches to the candidate
		// BEFORE the World is adopted, and is rolled back verbatim when adoption
		// is rejected (bad document, stale commit, or a failed lifecycle). This
		// closes the window where the new World was live next to the old document
		// and the old history.
		GLengine::Serialization::SceneDocument oldDocument = std::move(mSceneDocument);
		std::vector<RemovedObjectRow> oldRemovedObjects = std::move(mRemovedObjectRows);
		std::vector<RemovedLightRow> oldRemovedLights = std::move(mRemovedLightRows);
		const std::uint64_t oldLastExportedSerial = mLastExportedSerial;
		const std::size_t oldSavedDepth = mSavedDepth;
		const bool oldAutosavePending = mAutosavePending;
		const bool oldWrittenNotVerified = mWrittenNotVerified;
		std::string oldWrittenNotVerifiedPath = std::move(mWrittenNotVerifiedPath);
		const EditorSaveReceipt oldReceipt = mLastSaveReceipt;
		CommittedStateProvider oldCommittedState = std::move(mCommittedState);
		auto oldSessionPreview = std::move(mSessionPreview);
		const bool oldCommittedStatePending = mCommittedStatePending;
		const bool oldSaveQuarantined = mSaveQuarantined;
		std::string oldSaveQuarantineReason = std::move(mSaveQuarantineReason);
		EditCommandStack::Snapshot oldCommandState{};
		if (mCommands != nullptr) oldCommandState = mCommands->detachState();
		EditTransactionLog::Snapshot oldTransactionState{};
		if (mTransactions != nullptr) oldTransactionState = mTransactions->snapshotState();

		// The new document session becomes the visible state before adoption.
		mSceneDocument = std::move(candidate);
		clearRemovedRows();
		mLastExportedSerial = 0;
		if (mTransactions != nullptr) mTransactions->clear();
		if (mCommands != nullptr) mCommands->clear();
		mSavedDepth = 0;
		mAutosavePending = false;
		// A01: a successful replace starts a new document session; the previous
		// session's committed-state provider must not leak into it.
		mCommittedState = {};
		mSessionPreview = {};
		mCommittedStatePending = false;
		// A05: a replaced document session drops any pending unverified write
		// block; the hook seam is scenario configuration and stays installed.
		mWrittenNotVerified = false;
		mWrittenNotVerifiedPath.clear();
		mLastSaveReceipt = {};
		mSaveQuarantined = false;
		mSaveQuarantineReason.clear();

		std::string adoptError;
		if (mAdopt && !mAdopt(mSceneDocument.asset(), &adoptError))
		{
			// Adoption was rejected: the World was not exchanged (or the
			// transaction rolled itself back), so restore the old session.
			mSceneDocument = std::move(oldDocument);
			mRemovedObjectRows = std::move(oldRemovedObjects);
			mRemovedLightRows = std::move(oldRemovedLights);
			mLastExportedSerial = oldLastExportedSerial;
			mSavedDepth = oldSavedDepth;
			mAutosavePending = oldAutosavePending;
			mWrittenNotVerified = oldWrittenNotVerified;
			mWrittenNotVerifiedPath = std::move(oldWrittenNotVerifiedPath);
			mLastSaveReceipt = oldReceipt;
			mCommittedState = std::move(oldCommittedState);
			mSessionPreview = std::move(oldSessionPreview);
			mCommittedStatePending = oldCommittedStatePending;
			mSaveQuarantined = oldSaveQuarantined;
			mSaveQuarantineReason = std::move(oldSaveQuarantineReason);
			if (mCommands != nullptr) mCommands->restoreState(std::move(oldCommandState));
			if (mTransactions != nullptr) mTransactions->restoreState(std::move(oldTransactionState));
			if (error != nullptr) *error = adoptError.empty() ? "adopt failed" : adoptError;
			return false;
		}
		if (error != nullptr) error->clear();
		if (sceneAsset().hasSolarGenerator) mInitialSolarScene = mSceneDocument;
		else mInitialSolarScene.reset();
		addRecentPath(path());
		return true;
	}

	void EditorDocument::setSaveQuarantined(bool quarantined, std::string reason)
	{
		mSaveQuarantined = quarantined;
		mSaveQuarantineReason = quarantined ? std::move(reason) : std::string{};
	}

	bool EditorDocument::newDocument(const std::string& name, std::string* error)
	{
		GLengine::Serialization::SceneDocument candidate;
		return candidate.newDocument(name, error) && replace(std::move(candidate), error);
	}

	bool EditorDocument::open(const std::string& path, std::string* error)
	{
		GLengine::Serialization::SceneDocument candidate;
		return candidate.open(path, error) && replace(std::move(candidate), error);
	}

	bool EditorDocument::isSolarSample(const std::string& path)
	{
		if (path.empty()) return false;
		namespace fs = std::filesystem;
		const auto& project = GLengine::Serialization::ProjectPaths::instance();
		std::error_code ec;
		const auto target = fs::weakly_canonical(fs::path(path), ec);
		if (ec) return false;
		const auto root = project.isInitialized() ? fs::path(project.root())
			: target.parent_path().parent_path().parent_path();
		return fs::equivalent(target, root / "scene/samples/solar_system.scene", ec);
	}

	bool EditorDocument::restoreInitialSolarScene(std::string* error)
	{
		if (!mInitialSolarScene || previewActive())
		{
			if (error) *error = "Finish editing or open a solar scene first.";
			return false;
		}
		const bool savedOverOriginal = path() == mInitialSolarScene->path()
			&& sceneAsset() != mInitialSolarScene->asset();
		if (!replace(*mInitialSolarScene, error)) return false;
		if (savedOverOriginal) markDirty();
		return true;
	}

	bool EditorDocument::save(const std::string& path, std::string* error)
	{
		if (previewActive())
		{
			if (error) *error = "Finish or cancel the active edit before saving";
			return false;
		}
		EditorExportCandidate candidate;
		if (!exportCommitted(path, &candidate, error)) return false;
		const EditorSaveMode mode = (hasPath() && path == this->path()) ? EditorSaveMode::Save : EditorSaveMode::SaveAs;
		const EditorSaveReceipt receipt = commitCandidate(candidate, path, mode, error);
		return receipt.ok;
	}

	bool EditorDocument::save(std::string* error)
	{
		if (!hasPath())
		{
			if (error) *error = "document has no path; use save(path) or open a document first";
			return false;
		}
		return save(path(), error);
	}

	void EditorDocument::markDirty()
	{
		mSceneDocument.markDirty();
		if (mTransactions != nullptr)
		{
			mTransactions->markDirty();
		}
	}

	bool EditorDocument::isDirty() const
	{
		if (mCommands && mCommands->isDirty()) return true;
		// F1: dirty is the transaction log's state-identity comparison. The
		// saved stack depth is still tracked for the existing probes, but it is
		// no longer the source of truth.
		if (mTransactions != nullptr)
		{
			return mTransactions->isDirty();
		}

		return mSceneDocument.isDirty();
	}

	bool EditorDocument::canUndo() const
	{
		return mTransactions != nullptr && mTransactions->canUndo();
	}

	bool EditorDocument::canRedo() const
	{
		return mTransactions != nullptr && mTransactions->canRedo();
	}

	bool EditorDocument::undo()
	{
		if (!canUndo())
		{
			return false;
		}

		mTransactions->undoLatest();
		syncDirtyFlag();
		return true;
	}

	bool EditorDocument::redo()
	{
		if (!canRedo())
		{
			return false;
		}

		mTransactions->redoLatest();
		syncDirtyFlag();
		return true;
	}

	void EditorDocument::addRecentPath(const std::string& path)
	{
		if (path.empty())
		{
			return;
		}

		mRecentPaths.erase(
			std::remove(mRecentPaths.begin(), mRecentPaths.end(), path),
			mRecentPaths.end()
		);
		mRecentPaths.insert(mRecentPaths.begin(), path);
		if (mRecentPaths.size() > kMaxRecentPaths)
		{
			mRecentPaths.resize(kMaxRecentPaths);
		}
	}

	void EditorDocument::recordSavePoint()
	{
		if (mTransactions != nullptr)
		{
			mTransactions->markSaved();
			mSavedDepth = mTransactions->getDepth();
		}
		else
		{
			mSavedDepth = 0;
		}

		mSceneDocument.clearDirty();
		mAutosavePending = false;
	}

	void EditorDocument::syncDirtyFlag()
	{
		if (isDirty())
		{
			mSceneDocument.markDirty();
		}
		else
		{
			mSceneDocument.clearDirty();
		}
	}
}
