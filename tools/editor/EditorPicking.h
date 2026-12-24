#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "SelectionIdentity.h"
#include "EditorInputRouter.h"
#include "FrozenPick.h"
#include "../../core.h"

namespace GLframework
{
	class Object;
	class Scene;
}

namespace GL_EDITOR
{
	struct PickFrame;
	// Defined below; forward-declared so pickNearestFrozen() can name it before
	// the full struct (its by-value return type) is declared.
	struct EditorPickResult;

	// F5-4 (S3b of edit/selection-design.md v1.0): CPU approximate picking.
	//
	// Engineering contract (02-design §6.2/§6.3):
	//  - the ray is built from the *displayed* frame snapshot (PickFrame), never
	//    from a live camera, so a click resolves against what the user saw;
	//  - the near/far clip points are unprojected with inverse(projection*view);
	//  - AABBs are tested in model space and the local direction is NOT
	//    normalized, so the returned t keeps the world-distance parameterization
	//    of the segment (t in [0,1]);
	//  - the nearest hit wins; ties (|t - best| <= 1e-5*max(1,best)) are broken
	//    by canonical key order so the result is deterministic;
	//  - a missing bounds/singular matrix/stale generation is Invalid or Stale,
	//    never Miss: only a complete query without an intersection is a Miss.

	// Segment from the near plane (origin) to the far plane (origin + delta).
	struct EditorPickRay
	{
		bool valid{ false };
		std::string reason{};
		glm::vec3 origin{ 0.0f };
		glm::vec3 delta{ 0.0f };
	};

	struct EditorPickCandidate
	{
		SelectionKey key{};
		glm::mat4 worldMatrix{ 1.0f };
		glm::vec3 localBoundsMin{ 0.0f };
		glm::vec3 localBoundsMax{ 0.0f };
		// F5-4b: the object the key was built from, so a click can be applied to
		// the selection model without resolving the serialId back through a
		// separate table. Instanced candidates point at the host object.
		std::shared_ptr<GLframework::Object> object{};
	};

	struct EditorPickQuery
	{
		std::uint64_t documentGeneration{ 0 };
	};

	// A box intersects the visible depth range, including occluded bounds.
	// A host appears at most once, in scene traversal order.
	struct EditorBoxPickResult
	{
		ResolveStatus status{ ResolveStatus::Invalid };
		std::uint64_t generation{ 0 };
		std::vector<std::shared_ptr<GLframework::Object>> objects{};
	};

	EditorBoxPickResult pickBox(const PickFrame& frame, const EditorRect& rect,
		const std::vector<EditorPickCandidate>& candidates);

	// ---- M9 frozen picking (T18) -----------------------------------------
	// The pick path never resolves against live objects: it consumes the
	// frame-frozen candidate values (FrozenPick.h). See 09 C for the binding
	// rules: press-time frame, whole-batch version recheck, Invalid/Stale never
	// clear the selection.

	// Snapshots the CPU pick bounds of `scene` into pointer-free frozen
	// candidates for `documentGeneration`. Same candidate ordering, instance
	// expansion and bounds source as collectScenePickCandidates(), but no
	// shared_ptr<Object> is retained.
	bool collectFrozenPickCandidates(
		const std::shared_ptr<GLframework::Scene>& scene,
		std::uint64_t documentGeneration,
		std::vector<FrozenPickCandidate>& candidates,
		std::string* error = nullptr
	);

	// Same ray build, frustum cull, slab test, nearest-hit and tie rules as
	// pickNearest(), evaluated only against `candidates`. `query.documentGeneration`
	// must equal the generation the candidates were frozen for, otherwise the
	// result is Stale. A complete query with no hit is Miss; missing/ambiguous
	// bounds are never reported as Miss (Invalid/Stale instead).
	EditorPickResult pickNearestFrozen(
		const PickFrame& frame,
		const EditorPickRay& ray,
		const std::vector<FrozenPickCandidate>& candidates,
		const EditorPickQuery& query
	);

	// Result of a frozen box query: stable keys instead of object pointers.
	struct EditorFrozenBoxPickResult
	{
		ResolveStatus status{ ResolveStatus::Invalid };
		std::string reason{};
		std::uint64_t generation{ 0 };
		std::vector<SelectionKey> keys{};      // one per host, scene traversal order
	};

	// Same rect/frustum/occlusion rules as pickBox(), evaluated against
	// `candidates`: a host appears at most once, in stable traversal order,
	// carrying the key of its first matching candidate (host key for a host
	// candidate, instance-extended key for a visible instance slot).
	EditorFrozenBoxPickResult pickBoxFrozen(
		const PickFrame& frame,
		const EditorRect& rect,
		const std::vector<FrozenPickCandidate>& candidates
	);

	// M9 whole-batch live resolution: maps frozen keys to the live world in a
	// single GT step after the pick query. Every pinned key must resolve to
	// exactly one live candidate of the same generation and identity; any
	// missing, degraded, ambiguous or old-generation key rejects the whole
	// batch (returns false and sets `reason`; `resolvedKeys` is left empty).
	// `liveCandidates` is collected from the live scene at `currentGeneration`.
	bool resolveFrozenKeysLive(
		const std::vector<SelectionKey>& pinnedKeys,
		const std::vector<EditorPickCandidate>& liveCandidates,
		std::uint64_t currentGeneration,
		std::vector<SelectionKey>& resolvedKeys,
		std::string& reason
	);

	struct EditorPickHit
	{
		SelectionKey key{};
		float t{ 0.0f };
	};

	struct EditorPickResult
	{
		ResolveStatus status{ ResolveStatus::Miss };
		std::string reason{};
		std::optional<EditorPickHit> hit{};
		std::uint32_t candidateCount{ 0 };
		std::uint32_t testedCount{ 0 };
		std::uint32_t frustumCulledCount{ 0 };
		double pickMicroseconds{ 0.0 };
	};

	// F5-4b: one viewport click resolved against the displayed frame.
	struct EditorPickClickOutcome
	{
		EditorPickResult result{};
		std::shared_ptr<GLframework::Object> object{};
		bool hasInstance{ false };
		std::uint64_t stableInstanceIndex{ 0 };
	};

	// Builds the world-space segment for a content-rect point (top-left origin,
	// y down). Returns false with a reason when the frame is not usable.
	bool buildPickRay(
		const PickFrame& frame,
		float contentX,
		float contentY,
		EditorPickRay& ray,
		std::string* error = nullptr
	);

	// Model-space slab test. The segment is expressed by (origin, delta) and the
	// result t is in [0,1]. Returns false for a degenerate matrix or no hit;
	// `error` is only set for invalid input (singular world matrix).
	bool intersectPickSegmentModelAabb(
		const glm::mat4& worldMatrix,
		const glm::vec3& localBoundsMin,
		const glm::vec3& localBoundsMax,
		const EditorPickRay& ray,
		float* tOut,
		std::string* error = nullptr
	);

	// Conservative six-plane frustum cull for a world-space AABB (8 corners).
	bool worldAabbInsideFrustum(
		const glm::mat4& viewProjection,
		const glm::vec3& worldMin,
		const glm::vec3& worldMax
	);

	EditorPickResult pickNearest(
		const PickFrame& frame,
		const EditorPickRay& ray,
		const std::vector<EditorPickCandidate>& candidates,
		const EditorPickQuery& query
	);

	// Walks the render scene and expands meshes and instance sets into
	// candidates. Instanced meshes contribute one candidate per *visible* slot,
	// keyed by the stable instance index and the instance set epoch.
	bool collectScenePickCandidates(
		const std::shared_ptr<GLframework::Scene>& scene,
		std::uint64_t documentGeneration,
		std::vector<EditorPickCandidate>& candidates,
		std::string* error = nullptr
	);

	// F5-4b: one-shot viewport click pick (collect candidates from the live
	// scene, build the ray from the displayed frame, return the nearest hit and
	// the object it belongs to). Content coordinates are top-left origin, y down
	// in *logical* window pixels; the frame must be valid and current.
	EditorPickClickOutcome pickSceneAt(
		const PickFrame& frame,
		double contentX,
		double contentY,
		const std::shared_ptr<GLframework::Scene>& scene
	);

	// Canonical text of a key (only for diagnostics/tie tests).
	std::string canonicalKeyText(const SelectionKey& key);

	// FIX-3 / selection-design §6.4: warm the lazily computed local geometry
	// bounds of every mesh host reachable from `scene` *outside* the click path
	// (resource-ready point). The pick cache build then only reads cached bounds
	// and never issues a synchronous GPU readback. Returns the number of mesh
	// hosts visited. Safe to call repeatedly and on a null scene.
	std::size_t prewarmScenePickBounds(const std::shared_ptr<GLframework::Scene>& scene);
}
