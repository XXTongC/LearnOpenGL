#include "EditorSelectionOverlay.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <utility>

#include "../../third_party/imgui/imgui.h"

namespace GL_EDITOR
{
	namespace
	{
		constexpr float kPrimaryThickness = 2.0f;
		constexpr float kSecondaryThickness = 1.0f;

		bool isFiniteVec3(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}

		bool isFiniteMat4(const glm::mat4& matrix)
		{
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					if (!std::isfinite(matrix[column][row]))
					{
						return false;
					}
				}
			}
			return true;
		}

		// Signed distance to the six homogeneous clip planes (OpenGL -1..1):
		// inside is >= 0. Near plane is z + w >= 0; far plane is w - z >= 0.
		float planeDistance(int plane, const glm::vec4& clip)
		{
			switch (plane)
			{
			case 0: return clip.x + clip.w;
			case 1: return clip.w - clip.x;
			case 2: return clip.y + clip.w;
			case 3: return clip.w - clip.y;
			case 4: return clip.z + clip.w;
			default: return clip.w - clip.z;
			}
		}

		// Parametric clip of one edge (in homogeneous clip space) against the six
		// frustum planes. The parameter interval is kept in [0, 1] of the original
		// edge. Edges entirely outside any plane are rejected; surviving edges keep
		// their homogeneous coordinates so the caller can divide by w. Clipped
		// reports whether the endpoints were actually shortened (t0 > 0 or t1 < 1).
		bool clipEdgeToFrustum(glm::vec4& a, glm::vec4& b, bool& clipped)
		{
			clipped = false;
			const glm::vec4 originalA = a;
			const glm::vec4 originalB = b;
			float t0 = 0.0f;
			float t1 = 1.0f;
			for (int plane = 0; plane < 6; ++plane)
			{
				const float da = planeDistance(plane, originalA);
				const float db = planeDistance(plane, originalB);
				if (!std::isfinite(da) || !std::isfinite(db))
				{
					return false;
				}
				if (da < 0.0f && db < 0.0f)
				{
					return false;
				}
				if (da >= 0.0f && db >= 0.0f)
				{
					continue;
				}
				const float denominator = da - db;
				if (!(std::fabs(denominator) > 0.0f) || !std::isfinite(denominator))
				{
					return false;
				}
				const float t = da / denominator;
				if (da < 0.0f)
				{
					t0 = std::max(t0, t);
				}
				else
				{
					t1 = std::min(t1, t);
				}
				if (t0 > t1)
				{
					return false;
				}
			}
			if (t0 > 0.0f || t1 < 1.0f)
			{
				clipped = true;
				a = originalA + (originalB - originalA) * t0;
				b = originalA + (originalB - originalA) * t1;
			}
			return true;
		}

		// Perspective divide plus mapping of NDC (-1..1) into the content rectangle
		// (logical pixels, origin top-left, +y down). Endpoints with w <= 0 and
		// non-finite results are rejected.
		bool projectToScreen(const glm::vec4& clip, const EditorRect& rect, double& sx, double& sy)
		{
			if (!(clip.w > 0.0f) || !std::isfinite(clip.w))
			{
				return false;
			}
			if (!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z))
			{
				return false;
			}
			const double ndcX = static_cast<double>(clip.x) / static_cast<double>(clip.w);
			const double ndcY = static_cast<double>(clip.y) / static_cast<double>(clip.w);
			if (!std::isfinite(ndcX) || !std::isfinite(ndcY))
			{
				return false;
			}
			sx = rect.x + (ndcX * 0.5 + 0.5) * rect.width;
			sy = rect.y + (0.5 - ndcY * 0.5) * rect.height;
			return std::isfinite(sx) && std::isfinite(sy);
		}

		// Liang-Barsky clip of a screen-space segment against the content rectangle.
		// Returns false when the segment is entirely outside; clipped reports whether
		// either endpoint was moved onto the rectangle boundary.
		bool clipSegmentToRect(double& x0, double& y0, double& x1, double& y1, const EditorRect& rect, bool& clipped)
		{
			clipped = false;
			const double minX = rect.x;
			const double maxX = rect.x + rect.width;
			const double minY = rect.y;
			const double maxY = rect.y + rect.height;
			const double dx = x1 - x0;
			const double dy = y1 - y0;
			double t0 = 0.0;
			double t1 = 1.0;
			struct Edge
			{
				double p;
				double q;
			};
			const Edge edges[4] = {
				{ -dx, x0 - minX },
				{ dx, maxX - x0 },
				{ -dy, y0 - minY },
				{ dy, maxY - y0 },
			};
			for (const Edge& edge : edges)
			{
				if (edge.p == 0.0)
				{
					if (edge.q < 0.0)
					{
						return false;
					}
					continue;
				}
				const double r = edge.q / edge.p;
				if (edge.p < 0.0)
				{
					if (r > t1)
					{
						return false;
					}
					if (r > t0)
					{
						t0 = r;
					}
				}
				else
				{
					if (r < t0)
					{
						return false;
					}
					if (r < t1)
					{
						t1 = r;
					}
				}
			}
			if (t0 > 0.0 || t1 < 1.0)
			{
				clipped = true;
				const double originX = x0;
				const double originY = y0;
				x0 = originX + dx * t0;
				y0 = originY + dy * t0;
				x1 = originX + dx * t1;
				y1 = originY + dy * t1;
			}
			return std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1);
		}
	}

	std::vector<EditorOverlaySegment> buildSelectionOverlaySegments(
		const glm::mat4& viewProjection,
		const EditorRect& contentRect,
		const std::vector<EditorOverlayBox>& boxes,
		std::uint32_t* rejectedBoxes,
		std::uint32_t* clippedSegments)
	{
		std::uint32_t rejectedCount = 0;
		std::uint32_t clippedCount = 0;
		std::vector<EditorOverlaySegment> segments;

		const bool rectValid = std::isfinite(contentRect.x) && std::isfinite(contentRect.y)
			&& std::isfinite(contentRect.width) && std::isfinite(contentRect.height)
			&& contentRect.width > 0.0 && contentRect.height > 0.0;
		if (!rectValid || !isFiniteMat4(viewProjection))
		{
			// Nothing can be mapped into a usable content rectangle: every box is
			// treated as rejected rather than producing garbage coordinates.
			if (rejectedBoxes != nullptr)
			{
				*rejectedBoxes = static_cast<std::uint32_t>(boxes.size());
			}
			if (clippedSegments != nullptr)
			{
				*clippedSegments = 0;
			}
			return segments;
		}

		segments.reserve(boxes.size() * 12u);

		// Pass 0 = secondary boxes, pass 1 = primary boxes, so the primary style is
		// painted on top by the submitter. Input order is kept inside each pass.
		for (int pass = 0; pass < 2; ++pass)
		{
			const bool primaryPass = (pass == 1);
			for (const EditorOverlayBox& box : boxes)
			{
				if (box.primary != primaryPass)
				{
					continue;
				}
				bool boxVisible = false;
				if (isFiniteVec3(box.localMin) && isFiniteVec3(box.localMax) && isFiniteMat4(box.worldMatrix))
				{
					const glm::vec3 localLow = glm::min(box.localMin, box.localMax);
					const glm::vec3 localHigh = glm::max(box.localMin, box.localMax);
					glm::vec4 corners[8];
					bool cornersValid = true;
					for (int corner = 0; corner < 8; ++corner)
					{
						const glm::vec3 local(
							(corner & 1) != 0 ? localHigh.x : localLow.x,
							(corner & 2) != 0 ? localHigh.y : localLow.y,
							(corner & 4) != 0 ? localHigh.z : localLow.z);
						const glm::vec4 world = box.worldMatrix * glm::vec4(local, 1.0f);
						const glm::vec4 clip = viewProjection * world;
						corners[corner] = clip;
						if (!std::isfinite(world.x) || !std::isfinite(world.y) || !std::isfinite(world.z) || !std::isfinite(world.w)
							|| !std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) || !std::isfinite(clip.w))
						{
							cornersValid = false;
						}
					}
					if (cornersValid)
					{
						// 12 edges: for every corner, connect it to the corner whose index
						// differs in exactly one bit (three axes, each edge once).
						for (int corner = 0; corner < 8; ++corner)
						{
							for (int axis = 0; axis < 3; ++axis)
							{
								const int other = corner | (1 << axis);
								if (other == corner)
								{
									continue;
								}
								glm::vec4 a = corners[corner];
								glm::vec4 b = corners[other];
								bool edgeClipped = false;
								if (!clipEdgeToFrustum(a, b, edgeClipped))
								{
									continue;
								}
								if (!(a.w > 0.0f) || !(b.w > 0.0f))
								{
									continue;
								}
								double sx0 = 0.0;
								double sy0 = 0.0;
								double sx1 = 0.0;
								double sy1 = 0.0;
								if (!projectToScreen(a, contentRect, sx0, sy0) || !projectToScreen(b, contentRect, sx1, sy1))
								{
									continue;
								}
								bool rectClipped = false;
								if (!clipSegmentToRect(sx0, sy0, sx1, sy1, contentRect, rectClipped))
								{
									continue;
								}
								EditorOverlaySegment segment;
								segment.x0 = static_cast<float>(sx0);
								segment.y0 = static_cast<float>(sy0);
								segment.x1 = static_cast<float>(sx1);
								segment.y1 = static_cast<float>(sy1);
								segment.primary = primaryPass;
								if (!std::isfinite(segment.x0) || !std::isfinite(segment.y0)
									|| !std::isfinite(segment.x1) || !std::isfinite(segment.y1))
								{
									continue;
								}
								segments.push_back(segment);
								boxVisible = true;
								if (edgeClipped || rectClipped)
								{
									++clippedCount;
								}
							}
						}
					}
				}
				if (!boxVisible)
				{
					++rejectedCount;
				}
			}
		}

		if (rejectedBoxes != nullptr)
		{
			*rejectedBoxes = rejectedCount;
		}
		if (clippedSegments != nullptr)
		{
			*clippedSegments = clippedCount;
		}
		return segments;
	}

	void drawSelectionRect(const EditorRect& rect)
	{
		if (!(rect.width > 0 && rect.height > 0)) return;
		const ImVec2 minPoint(static_cast<float>(rect.x), static_cast<float>(rect.y));
		const ImVec2 maxPoint(static_cast<float>(rect.x + rect.width), static_cast<float>(rect.y + rect.height));
		auto* draw = ImGui::GetBackgroundDrawList();
		draw->AddRectFilled(minPoint, maxPoint, IM_COL32(87, 184, 255, 36));
		draw->AddRect(minPoint, maxPoint, IM_COL32(87, 184, 255, 255));
	}

	void drawSelectionOverlay(const std::vector<EditorOverlaySegment>& segments)
	{
		if (segments.empty())
		{
			return;
		}
		ImDrawList* drawList = ImGui::GetBackgroundDrawList();
		if (drawList == nullptr)
		{
			return;
		}
		const ImU32 primaryColor = IM_COL32(0xFF, 0xB3, 0x47, 0xFF);
		const ImU32 secondaryColor = IM_COL32(0x57, 0xB8, 0xFF, 0xFF);
		for (const EditorOverlaySegment& segment : segments)
		{
			if (!std::isfinite(segment.x0) || !std::isfinite(segment.y0)
				|| !std::isfinite(segment.x1) || !std::isfinite(segment.y1))
			{
				continue;
			}
			drawList->AddLine(
				ImVec2(segment.x0, segment.y0),
				ImVec2(segment.x1, segment.y1),
				segment.primary ? primaryColor : secondaryColor,
				segment.primary ? kPrimaryThickness : kSecondaryThickness);
		}
	}
}

namespace GL_EDITOR
{
	EditorOverlaySelfCheck runEditorSelectionOverlaySelfCheck()
	{
		EditorOverlaySelfCheck result;
		const EditorRect rect{ 0.0, 0.0, 800.0, 600.0 };
		const glm::mat4 view = glm::lookAt(
			glm::vec3(0.0f, 0.0f, 5.0f),
			glm::vec3(0.0f, 0.0f, 0.0f),
			glm::vec3(0.0f, 1.0f, 0.0f));
		const glm::mat4 projection = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
		const glm::mat4 viewProjection = projection * view;

		const auto allFinite = [](const std::vector<EditorOverlaySegment>& segments)
		{
			for (const EditorOverlaySegment& segment : segments)
			{
				if (!std::isfinite(segment.x0) || !std::isfinite(segment.y0)
					|| !std::isfinite(segment.x1) || !std::isfinite(segment.y1))
				{
					return false;
				}
			}
			return true;
		};
		const auto allInsideRect = [&rect](const std::vector<EditorOverlaySegment>& segments)
		{
			const double maxX = rect.x + rect.width;
			const double maxY = rect.y + rect.height;
			for (const EditorOverlaySegment& segment : segments)
			{
				if (segment.x0 < rect.x - 1e-2 || segment.x0 > maxX + 1e-2
					|| segment.x1 < rect.x - 1e-2 || segment.x1 > maxX + 1e-2
					|| segment.y0 < rect.y - 1e-2 || segment.y0 > maxY + 1e-2
					|| segment.y1 < rect.y - 1e-2 || segment.y1 > maxY + 1e-2)
				{
					return false;
				}
			}
			return true;
		};

		// 1. Identity cube in front of the camera: 12 edges, all primary, finite,
		//    inside the content rectangle, centred on (400, 300) with 8 corners.
		{
			EditorOverlayBox box;
			box.localMin = glm::vec3(-0.5f);
			box.localMax = glm::vec3(0.5f);
			box.worldMatrix = glm::mat4(1.0f);
			box.primary = true;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ box };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			bool ok = segments.size() == 12u && rejected == 0u && clipped == 0u && allFinite(segments) && allInsideRect(segments);
			double sumX = 0.0;
			double sumY = 0.0;
			int positiveLengthEdges = 0;
			std::set<std::pair<long long, long long>> uniqueCorners;
			for (const EditorOverlaySegment& segment : segments)
			{
				if (!segment.primary)
				{
					ok = false;
				}
				sumX += (static_cast<double>(segment.x0) + static_cast<double>(segment.x1)) * 0.5;
				sumY += (static_cast<double>(segment.y0) + static_cast<double>(segment.y1)) * 0.5;
				if (std::hypot(static_cast<double>(segment.x1) - segment.x0, static_cast<double>(segment.y1) - segment.y0) > 0.5)
				{
					++positiveLengthEdges;
				}
				uniqueCorners.insert({ std::llround(segment.x0 * 100.0), std::llround(segment.y0 * 100.0) });
				uniqueCorners.insert({ std::llround(segment.x1 * 100.0), std::llround(segment.y1 * 100.0) });
			}
			if (segments.size() == 12u)
			{
				if (std::fabs(sumX / static_cast<double>(segments.size()) - 400.0) > 0.5
					|| std::fabs(sumY / static_cast<double>(segments.size()) - 300.0) > 0.5)
				{
					ok = false;
				}
			}
			if (positiveLengthEdges != 12 || uniqueCorners.size() != 8u)
			{
				ok = false;
			}
			result.identityBoxEdges = ok;
		}

		// 2. Screen mapping: a point box at the world origin projects to NDC (0, 0),
		//    i.e. exactly the content rectangle centre (400, 300).
		{
			EditorOverlayBox box;
			box.localMin = glm::vec3(0.0f);
			box.localMax = glm::vec3(0.0f);
			box.worldMatrix = glm::mat4(1.0f);
			box.primary = true;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ box };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			bool ok = !segments.empty() && rejected == 0u && allFinite(segments);
			for (const EditorOverlaySegment& segment : segments)
			{
				if (!segment.primary
					|| std::fabs(segment.x0 - 400.0f) > 0.01f || std::fabs(segment.y0 - 300.0f) > 0.01f
					|| std::fabs(segment.x1 - 400.0f) > 0.01f || std::fabs(segment.y1 - 300.0f) > 0.01f)
				{
					ok = false;
					break;
				}
			}
			result.screenMapping = ok;
		}

		// 3. Primary ordering: input is [primary, secondary]; output must be all
		//    secondary segments first (12), then all primary segments (12).
		{
			EditorOverlayBox primaryBox;
			primaryBox.localMin = glm::vec3(-0.5f);
			primaryBox.localMax = glm::vec3(0.5f);
			primaryBox.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 0.0f, 0.0f));
			primaryBox.primary = true;
			EditorOverlayBox secondaryBox;
			secondaryBox.localMin = glm::vec3(-0.5f);
			secondaryBox.localMax = glm::vec3(0.5f);
			secondaryBox.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(-2.0f, 0.0f, 0.0f));
			secondaryBox.primary = false;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ primaryBox, secondaryBox };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			bool ok = segments.size() == 24u && rejected == 0u && clipped == 0u && allFinite(segments) && allInsideRect(segments);
			if (segments.size() == 24u)
			{
				for (std::size_t index = 0; index < 12u; ++index)
				{
					if (segments[index].primary)
					{
						ok = false;
					}
				}
				for (std::size_t index = 12u; index < 24u; ++index)
				{
					if (!segments[index].primary)
					{
						ok = false;
					}
				}
			}
			result.primaryOrdering = ok;
			result.segmentCount = static_cast<std::uint32_t>(segments.size());
		}

		// 4. Near-plane straddle: a small cube whose world z spans [-0.15, -0.05]
		//    around the near plane z = -0.1. The four front-face edges survive
		//    untouched, the four back-face edges are culled and the four edges
		//    crossing the near plane are shortened at z = -0.1 (clipped == 4).
		{
			const glm::mat4 nearViewProjection = projection * glm::mat4(1.0f); // camera at origin looking down -Z
			EditorOverlayBox box;
			box.localMin = glm::vec3(-0.05f, -0.05f, -0.05f);
			box.localMax = glm::vec3(0.05f, 0.05f, 0.05f);
			box.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, -0.1f));
			box.primary = true;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ box };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(nearViewProjection, rect, boxes, &rejected, &clipped);
			result.clippedCount = clipped;
			result.nearClip = segments.size() == 8u && rejected == 0u && clipped == 4u && allFinite(segments) && allInsideRect(segments);
		}

		// 5. Fully behind the camera: translated to world z = +10 while the camera
		//    sits at z = +5 looking at the origin. No segment, one rejected box.
		{
			EditorOverlayBox box;
			box.localMin = glm::vec3(-0.5f);
			box.localMax = glm::vec3(0.5f);
			box.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 10.0f));
			box.primary = true;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ box };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			result.fullyBehindRejected = segments.empty() && rejected == 1u && clipped == 0u;
		}

		// 6. Content-rect clip: the cube is shifted so its right half lies beyond
		//    the right edge of the 800 px wide rectangle. Only the edges that stay
		//    (partially) inside survive, shortened onto x = 800, and all output
		//    coordinates stay inside the rectangle.
		{
			EditorOverlayBox box;
			box.localMin = glm::vec3(-0.5f);
			box.localMax = glm::vec3(0.5f);
			box.worldMatrix = glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f));
			box.primary = true;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ box };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			bool touchesRightEdge = false;
			for (const EditorOverlaySegment& segment : segments)
			{
				if (std::fabs(segment.x0 - 800.0f) < 0.05f || std::fabs(segment.x1 - 800.0f) < 0.05f)
				{
					touchesRightEdge = true;
				}
			}
			result.screenClip = segments.size() == 8u && rejected == 0u && clipped == 4u
				&& allFinite(segments) && allInsideRect(segments) && touchesRightEdge;
		}

		// 7. NaN inputs: a NaN world matrix and a NaN local bound must not crash,
		//    must produce no segment and must be counted as rejected boxes.
		{
			const float nan = std::numeric_limits<float>::quiet_NaN();
			EditorOverlayBox matrixNaN;
			matrixNaN.localMin = glm::vec3(-0.5f);
			matrixNaN.localMax = glm::vec3(0.5f);
			matrixNaN.worldMatrix = glm::mat4(1.0f);
			matrixNaN.worldMatrix[3][0] = nan;
			matrixNaN.primary = true;
			EditorOverlayBox boundNaN;
			boundNaN.localMin = glm::vec3(nan, -0.5f, -0.5f);
			boundNaN.localMax = glm::vec3(0.5f);
			boundNaN.worldMatrix = glm::mat4(1.0f);
			boundNaN.primary = false;
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes{ matrixNaN, boundNaN };
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			result.nanRejected = segments.empty() && rejected == 2u && clipped == 0u;
		}

		// 8. Empty box list: no segment and drawSelectionOverlay(empty) must return
		//    before touching ImGui (this runs without an ImGui context).
		{
			std::uint32_t rejected = 0xFFFFFFFFu;
			std::uint32_t clipped = 0xFFFFFFFFu;
			const std::vector<EditorOverlayBox> boxes;
			const std::vector<EditorOverlaySegment> segments = buildSelectionOverlaySegments(viewProjection, rect, boxes, &rejected, &clipped);
			drawSelectionOverlay(segments);
			result.emptyNoDraw = segments.empty() && rejected == 0u && clipped == 0u;
		}

		result.passed = result.identityBoxEdges && result.nearClip && result.fullyBehindRejected
			&& result.screenClip && result.nanRejected && result.primaryOrdering
			&& result.emptyNoDraw && result.screenMapping;
		return result;
	}
}
