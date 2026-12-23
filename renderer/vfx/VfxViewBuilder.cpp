#include "VfxViewBuilder.h"

// VFX effect system — CPU view packet builder (task book 07 C5, F4).
//
// Pure CPU: this translation unit does not include GL headers and does not
// touch any engine/GL state. All geometry is produced in double precision and
// only rounded to float at the packet boundary, so a 62-point trail keeps the
// reference tolerances of the simulation core.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "mesh/mesh.h"
#include "renderer/VisibilityView.h"

namespace GL_VFX
{
	namespace
	{
		constexpr double kPi = 3.14159265358979323846;
		constexpr double kMinSegmentLength = 1e-5;
		// Below this width the two edge vertices collapse onto the centerline;
		// the point carries no visible area and is skipped.
		constexpr double kMinHalfWidth = 1e-9;

		double dot(const Vec3& a, const Vec3& b)
		{
			return a.x * b.x + a.y * b.y + a.z * b.z;
		}

		Vec3 cross(const Vec3& a, const Vec3& b)
		{
			return Vec3(
				a.y * b.z - a.z * b.y,
				a.z * b.x - a.x * b.z,
				a.x * b.y - a.y * b.x
			);
		}

		bool normalize(Vec3& value)
		{
			const double lengthSquared = value.lengthSquared();
			if (!(lengthSquared > 1e-24) || !std::isfinite(lengthSquared))
			{
				return false;
			}
			value = value / std::sqrt(lengthSquared);
			return value.finite();
		}

		float clampFloat(float value, float lo, float hi)
		{
			return value < lo ? lo : (value > hi ? hi : value);
		}

		double clampDouble(double value, double lo, double hi)
		{
			return value < lo ? lo : (value > hi ? hi : value);
		}

		bool finiteMatrix(const glm::mat4& matrix)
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

		glm::dmat4 toDoubleMatrix(const glm::mat4& matrix)
		{
			glm::dmat4 out{ 1.0 };
			for (int column = 0; column < 4; ++column)
			{
				for (int row = 0; row < 4; ++row)
				{
					out[column][row] = static_cast<double>(matrix[column][row]);
				}
			}
			return out;
		}

		// Deterministic value noise in [0,1) for the half-width perturbation.
		double hash01(double value)
		{
			const double s = std::sin(value * 12.9898) * 43758.5453;
			return s - std::floor(s);
		}

		struct CameraBasis
		{
			Vec3 right{};
			Vec3 up{};
			Vec3 forward{};
		};

		// World-space camera axes recovered from the view matrix rows. right =
		// row 0, up = row 1, forward (= direction the camera looks at) = -row 2.
		CameraBasis cameraBasisFromView(const glm::mat4& view)
		{
			CameraBasis basis{};
			basis.right = Vec3(view[0][0], view[1][0], view[2][0]);
			basis.up = Vec3(view[0][1], view[1][1], view[2][1]);
			basis.forward = Vec3(-view[0][2], -view[1][2], -view[2][2]);
			return basis;
		}

		double viewDepth(const glm::dmat4& viewMatrix, const Vec3& position)
		{
			const glm::dvec4 viewPosition = viewMatrix * glm::dvec4(position.x, position.y, position.z, 1.0);
			return -viewPosition.z;
		}

		// World units per pixel at the given view depth (design 02 §4):
		// perspective 2 * depth / (H * |Pyy|), orthographic 2 / (H * |Pyy|).
		// Returns 0 and usable=false when the projection cannot be used; the
		// caller then skips the pixel floor instead of dividing by zero.
		double worldPerPixel(const glm::mat4& projection, bool orthographic, int viewportHeight, double depth, bool& usable)
		{
			usable = false;
			if (viewportHeight <= 0)
			{
				return 0.0;
			}
			const double pyy = std::abs(static_cast<double>(projection[1][1]));
			if (!(pyy > 1e-8) || !std::isfinite(pyy))
			{
				return 0.0;
			}
			usable = true;
			if (orthographic)
			{
				return 2.0 / (static_cast<double>(viewportHeight) * pyy);
			}
			const double safeDepth = std::max(depth, 1e-4);
			return 2.0 * safeDepth / (static_cast<double>(viewportHeight) * pyy);
		}

		double worldPerPixelAtNear(const glm::mat4& projection, bool orthographic, int viewportHeight, float nearClip)
		{
			bool usable = false;
			const double depth = orthographic ? 1.0 : std::max(1e-4, static_cast<double>(nearClip));
			const double wpp = worldPerPixel(projection, orthographic, viewportHeight, depth, usable);
			return usable ? wpp : 0.0;
		}

		struct WorkPoint
		{
			Vec3 position{};
			double arc{ 0.0 };
			float ageNormalized{ 0.0f };
			float radianceScale{ 1.0f };
			float emitScale{ 1.0f };
		};

		struct RibbonSegment
		{
			std::vector<WorkPoint> points;
			double length{ 0.0 };
		};

		// Age-clip and split the retained centerline into contiguous segments.
		// Expired samples (age >= lifeTicks) are cut from the head; a break in
		// segmentId (or a skipped / non-finite sample) ends the current segment
		// so no triangle ever bridges two segments.
		std::vector<RibbonSegment> collectRibbonSegments(
			const EffectSnapshot& effect,
			Tick tick,
			int maxPoints,
			ViewBuildStats& stats
		)
		{
			std::vector<RibbonSegment> segments{};
			const RibbonConfig& config = *effect.recipe->ribbon;
			const int lifeTicks = std::max(1, config.lifeTicks);
			std::vector<WorkPoint> current{};
			std::uint32_t lastSegmentId = 0;
			bool open = false;

			auto closeCurrent = [&]()
			{
				if (current.empty())
				{
					return;
				}
				if (current.size() < 2)
				{
					++stats.dropped;
					current.clear();
					return;
				}
				double arc = 0.0;
				for (std::size_t i = 0; i < current.size(); ++i)
				{
					if (i > 0)
					{
						const double step = (current[i].position - current[i - 1].position).length();
						if (std::isfinite(step))
						{
							arc += step;
						}
					}
					current[i].arc = arc;
				}
				if (!std::isfinite(arc) || arc < kMinSegmentLength)
				{
					// Zero-length / sub-epsilon segment: nothing to draw.
					++stats.dropped;
					current.clear();
					return;
				}
				RibbonSegment segment{};
				segment.points = std::move(current);
				segment.length = arc;
				segments.push_back(std::move(segment));
				current.clear();
			};

			for (const CenterlinePoint& sample : effect.centerline)
			{
				if (!sample.position.finite())
				{
					++stats.nonFiniteSkipped;
					++stats.dropped;
					closeCurrent();
					open = false;
					continue;
				}
				const Tick ageTicks = tick > sample.tick ? tick - sample.tick : 0;
				const double age = static_cast<double>(ageTicks) / static_cast<double>(lifeTicks);
				if (!(age < 1.0))
				{
					// Age-clipped: the trail fades out toward its old end. The
					// head keeps aging even when emission has stopped because
					// age is measured against the snapshot tick.
					closeCurrent();
					open = false;
					continue;
				}
				if (!open || sample.segmentId != lastSegmentId)
				{
					closeCurrent();
					lastSegmentId = sample.segmentId;
					open = true;
				}
				WorkPoint point{};
				point.position = sample.position;
				point.ageNormalized = clampFloat(static_cast<float>(age), 0.0f, 1.0f);
				point.radianceScale = std::isfinite(sample.radianceScale) ? std::max(0.0f, sample.radianceScale) : 1.0f;
				point.emitScale = std::isfinite(sample.emitScale) ? std::max(0.0f, sample.emitScale) : 1.0f;
				current.push_back(point);
			}
			closeCurrent();
			(void)maxPoints;
			return segments;
		}

		// Uniform arc-length resampling: both endpoints are kept and every
		// intermediate sample is interpolated in world position, age and
		// radiance scale. Never produces more points than the segment holds.
		std::vector<WorkPoint> resampleSegment(const std::vector<WorkPoint>& points, int targetCount)
		{
			if (targetCount >= static_cast<int>(points.size()))
			{
				return points;
			}
			std::vector<WorkPoint> out{};
			out.reserve(static_cast<std::size_t>(targetCount));
			const double total = points.back().arc;
			for (int j = 0; j < targetCount; ++j)
			{
				const double u = total * static_cast<double>(j) / static_cast<double>(targetCount - 1);
				std::size_t k = 0;
				while (k + 2 < points.size() && points[k + 1].arc < u)
				{
					++k;
				}
				const WorkPoint& a = points[k];
				const WorkPoint& b = points[k + 1];
				const double span = b.arc - a.arc;
				const double t = span > 1e-12 ? clampDouble((u - a.arc) / span, 0.0, 1.0) : 0.0;
				WorkPoint point{};
				point.position = lerp(a.position, b.position, t);
				point.arc = u;
				point.ageNormalized = static_cast<float>(a.ageNormalized + (b.ageNormalized - a.ageNormalized) * t);
				point.radianceScale = static_cast<float>(a.radianceScale + (b.radianceScale - a.radianceScale) * t);
				point.emitScale = static_cast<float>(a.emitScale + (b.emitScale - a.emitScale) * t);
				out.push_back(point);
			}
			return out;
		}

		// Budget the per-layer point limit across the live segments: each kept
		// segment needs both endpoints, the remainder is shared by arc length.
		// When there are more segments than the budget can hold, the shortest
		// segments are dropped. The total number of points across all segments
		// never exceeds maxPoints, so a layer can never exceed 126 triangles.
		void applyPointBudget(std::vector<RibbonSegment>& segments, int maxPoints, ViewBuildStats& stats)
		{
			std::size_t totalPoints = 0;
			for (const RibbonSegment& segment : segments)
			{
				totalPoints += segment.points.size();
			}
			if (totalPoints <= static_cast<std::size_t>(maxPoints))
			{
				return;
			}

			const std::size_t maxSegments = static_cast<std::size_t>(maxPoints / 2);
			if (segments.size() > maxSegments)
			{
				std::vector<std::size_t> order(segments.size());
				for (std::size_t i = 0; i < order.size(); ++i)
				{
					order[i] = i;
				}
				std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b)
				{
					return segments[a].length > segments[b].length;
				});
				std::vector<bool> keep(segments.size(), false);
				for (std::size_t i = 0; i < maxSegments; ++i)
				{
					keep[order[i]] = true;
				}
				std::vector<RibbonSegment> kept{};
				kept.reserve(maxSegments);
				for (std::size_t i = 0; i < segments.size(); ++i)
				{
					if (keep[i])
					{
						kept.push_back(std::move(segments[i]));
					}
					else
					{
						++stats.dropped;
					}
				}
				segments = std::move(kept);
			}

			const std::size_t count = segments.size();
			if (count == 0)
			{
				return;
			}
			double totalLength = 0.0;
			for (const RibbonSegment& segment : segments)
			{
				totalLength += segment.length;
			}
			std::vector<int> budget(count, 2);
			const int remaining = maxPoints - 2 * static_cast<int>(count);
			if (remaining > 0 && totalLength > 1e-12)
			{
				struct Share
				{
					std::size_t index{ 0 };
					double fraction{ 0.0 };
					int extra{ 0 };
				};
				std::vector<Share> shares{};
				shares.reserve(count);
				int used = 0;
				for (std::size_t i = 0; i < count; ++i)
				{
					const double exact = static_cast<double>(remaining) * (segments[i].length / totalLength);
					const int extra = static_cast<int>(std::floor(exact));
					shares.push_back(Share{ i, exact - static_cast<double>(extra), extra });
					used += extra;
				}
				int leftover = remaining - used;
				std::stable_sort(shares.begin(), shares.end(), [](const Share& a, const Share& b)
				{
					return a.fraction > b.fraction;
				});
				for (std::size_t i = 0; i < shares.size() && leftover > 0; ++i, --leftover)
				{
					shares[i].extra += 1;
				}
				for (const Share& share : shares)
				{
					budget[share.index] = 2 + share.extra;
				}
			}

			for (std::size_t i = 0; i < count; ++i)
			{
				const int original = static_cast<int>(segments[i].points.size());
				const int wanted = std::min(budget[i], original);
				if (wanted < original)
				{
					segments[i].points = resampleSegment(segments[i].points, wanted);
					segments[i].length = segments[i].points.back().arc;
					++stats.resampledSegments;
				}
			}
		}

		WorkPoint interpolateWorkPoint(const WorkPoint& a, const WorkPoint& b, double t)
		{
			const double clamped = clampDouble(t, 0.0, 1.0);
			WorkPoint point{};
			point.position = lerp(a.position, b.position, clamped);
			point.arc = a.arc + (b.arc - a.arc) * clamped;
			point.ageNormalized = static_cast<float>(a.ageNormalized + (b.ageNormalized - a.ageNormalized) * clamped);
			point.radianceScale = static_cast<float>(a.radianceScale + (b.radianceScale - a.radianceScale) * clamped);
			point.emitScale = static_cast<float>(a.emitScale + (b.emitScale - a.emitScale) * clamped);
			return point;
		}

		// Clip a polyline against the plane depth >= clipDepth. Crossing edges
		// get an interpolated vertex (position, arc, age, scales) at the
		// intersection, so no vertex behind the camera ever reaches the
		// projection divide. The input polyline is not modified.
		std::vector<std::vector<WorkPoint>> clipPolylineToNearPlane(
			const std::vector<WorkPoint>& points,
			const glm::dmat4& viewMatrix,
			double clipDepth,
			bool clipEnabled
		)
		{
			std::vector<std::vector<WorkPoint>> result{};
			if (!clipEnabled)
			{
				if (points.size() >= 2)
				{
					result.push_back(points);
				}
				return result;
			}
			if (points.size() < 2)
			{
				return result;
			}

			std::vector<WorkPoint> current{};
			auto finish = [&]()
			{
				if (current.size() >= 2)
				{
					result.push_back(std::move(current));
				}
				current.clear();
			};

			double depthA = viewDepth(viewMatrix, points[0].position);
			for (std::size_t i = 0; i + 1 < points.size(); ++i)
			{
				const WorkPoint& a = points[i];
				const WorkPoint& b = points[i + 1];
				const double depthB = viewDepth(viewMatrix, b.position);
				const bool inA = depthA >= clipDepth;
				const bool inB = depthB >= clipDepth;
				if (inA && inB)
				{
					if (current.empty())
					{
						current.push_back(a);
					}
					current.push_back(b);
				}
				else if (inA && !inB)
				{
					if (current.empty())
					{
						current.push_back(a);
					}
					const double span = depthB - depthA;
					const double t = std::abs(span) > 1e-12 ? (clipDepth - depthA) / span : 0.0;
					current.push_back(interpolateWorkPoint(a, b, t));
					finish();
				}
				else if (!inA && inB)
				{
					const double span = depthB - depthA;
					const double t = std::abs(span) > 1e-12 ? (clipDepth - depthA) / span : 0.0;
					current.push_back(interpolateWorkPoint(a, b, t));
					current.push_back(b);
				}
				else
				{
					finish();
				}
				depthA = depthB;
			}
			finish();
			return result;
		}

		struct ShapedPoint
		{
			WorkPoint point{};
			Vec3 side{};
			double halfWidth{ 0.0 };
			Vec3 linearColor{};
			float coverage{ 0.0f };
		};

		void appendFloat3(float out[3], const Vec3& value)
		{
			out[0] = static_cast<float>(value.x);
			out[1] = static_cast<float>(value.y);
			out[2] = static_cast<float>(value.z);
		}

		bool finiteFloat3(const float value[3])
		{
			return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2]);
		}

		// Emits the vertices and indices of one already-clipped ribbon polyline
		// (design 02 §4): per layer, per point two vertices L/R offset along the
		// side vector by the age / pixel-floor / noise shaped half width.
		void emitRibbonPolyline(
			const std::vector<WorkPoint>& polyline,
			double segmentLength,
			const EffectSnapshot& effect,
			const RibbonConfig& config,
			const ViewInput& view,
			const CameraBasis& basis,
			const glm::dmat4& viewMatrix,
			ViewPacket& packet,
			ViewBuildStats& stats,
			std::uint32_t effectIndex
		)
		{
			const EffectRecipe& recipe = *effect.recipe;
			const std::size_t count = polyline.size();
			if (count < 2)
			{
				return;
			}
			const double spatialScale = (std::isfinite(effect.spatialScale) && effect.spatialScale > 0.0f)
				? static_cast<double>(effect.spatialScale)
				: 1.0;
			const double intensity = static_cast<double>(recipe.intensity) * static_cast<double>(effect.intensity);

			// Per-point width, colour and coverage. Points whose width collapses
			// to zero (width curve ends at zero, non-finite noise, ...) split the
			// run and are dropped.
			std::vector<ShapedPoint> shaped(count);
			std::vector<bool> valid(count, false);
			for (std::size_t i = 0; i < count; ++i)
			{
				const WorkPoint& point = polyline[i];
				if (!point.position.finite() || !std::isfinite(point.arc) || !std::isfinite(point.ageNormalized))
				{
					++stats.nonFiniteSkipped;
					++stats.dropped;
					continue;
				}
				const double depth = viewDepth(viewMatrix, point.position);
				const float age = clampFloat(point.ageNormalized, 0.0f, 1.0f);
				const double widthCurve = recipe.hasWidth ? static_cast<double>(clampFloat(recipe.width.evaluate(age), 0.0f, 4.0f)) : 1.0;
				bool wppUsable = false;
				const double wpp = worldPerPixel(view.projection, view.orthographic, view.viewportHeight, depth, wppUsable);
				const double baseHalf = 0.5 * static_cast<double>(config.width) * spatialScale * widthCurve;
				double floorHalf = 0.0;
				if (wppUsable && config.minPixels > 0.0f)
				{
					floorHalf = 0.5 * static_cast<double>(config.minPixels) * wpp * widthCurve;
				}
				double halfWidth = std::max(baseHalf, floorHalf);
				if (config.noise > 0.0f)
				{
					const double h = hash01(
						point.arc * 0.9137 +
						static_cast<double>(effect.effectOrdinal) * 17.31 +
						static_cast<double>(effect.seed) * 0.713 +
						0.37);
					halfWidth *= 1.0 + static_cast<double>(config.noise) * (2.0 * h - 1.0);
				}
				if (!std::isfinite(halfWidth) || halfWidth <= kMinHalfWidth)
				{
					++stats.dropped;
					continue;
				}
				const Vec3 baseColor = recipe.color.evaluate(age);
				const double coverage = clampDouble(static_cast<double>(recipe.radiance.evaluate(age)), 0.0, 1.0);
				const double scale = std::max(0.0, intensity * static_cast<double>(point.radianceScale));
				const Vec3 linearColor = baseColor * scale;
				if (!linearColor.finite() || !std::isfinite(coverage))
				{
					++stats.nonFiniteSkipped;
					++stats.dropped;
					continue;
				}
				shaped[i].point = point;
				shaped[i].halfWidth = halfWidth;
				shaped[i].linearColor = linearColor;
				shaped[i].coverage = static_cast<float>(coverage);
				valid[i] = true;
			}

			// Tangent by central difference and side = cross(tangent, toCamera).
			// Degenerate sides project the previous valid side, then the camera
			// right / up; adjacent sides are sign-aligned to avoid band folds.
			std::vector<Vec3> tangents(count);
			std::vector<bool> tangentValid(count, false);
			for (std::size_t i = 0; i < count; ++i)
			{
				if (!valid[i])
				{
					continue;
				}
				Vec3 tangent{};
				if (i == 0)
				{
					tangent = polyline[1].position - polyline[0].position;
				}
				else if (i + 1 == count)
				{
					tangent = polyline[count - 1].position - polyline[count - 2].position;
				}
				else
				{
					tangent = polyline[i + 1].position - polyline[i - 1].position;
				}
				if (normalize(tangent))
				{
					tangents[i] = tangent;
					tangentValid[i] = true;
				}
			}
			for (std::size_t i = 0; i < count; ++i)
			{
				if (!valid[i] || tangentValid[i])
				{
					continue;
				}
				for (std::size_t j = i; j > 0; --j)
				{
					if (valid[j - 1] && tangentValid[j - 1])
					{
						tangents[i] = tangents[j - 1];
						tangentValid[i] = true;
						break;
					}
				}
				if (tangentValid[i])
				{
					continue;
				}
				for (std::size_t j = i + 1; j < count; ++j)
				{
					if (valid[j] && tangentValid[j])
					{
						tangents[i] = tangents[j];
						tangentValid[i] = true;
						break;
					}
				}
			}

			std::vector<Vec3> sides(count);
			std::vector<bool> sideValid(count, false);
			Vec3 previousSide{};
			bool hasPreviousSide = false;
			for (std::size_t i = 0; i < count; ++i)
			{
				if (!valid[i] || !tangentValid[i])
				{
					continue;
				}
				Vec3 toCamera = basis.forward;
				if (!view.orthographic)
				{
					toCamera = view.cameraPosition - shaped[i].point.position;
					if (!normalize(toCamera))
					{
						toCamera = basis.forward;
					}
				}
				Vec3 side = cross(tangents[i], toCamera);
				if (!normalize(side))
				{
					bool resolved = false;
					const Vec3 candidates[3] = { hasPreviousSide ? previousSide : Vec3{}, basis.right, basis.up };
					for (int candidate = 0; candidate < 3 && !resolved; ++candidate)
					{
						if (candidate == 0 && !hasPreviousSide)
						{
							continue;
						}
						Vec3 projected = candidates[candidate] - tangents[i] * dot(candidates[candidate], tangents[i]);
						if (normalize(projected))
						{
							side = projected;
							resolved = true;
						}
					}
					if (!resolved)
					{
						++stats.dropped;
						continue;
					}
				}
				if (hasPreviousSide && dot(side, previousSide) < 0.0)
				{
					side = side * -1.0;
				}
				sides[i] = side;
				sideValid[i] = true;
				shaped[i].side = side;
				previousSide = side;
				hasPreviousSide = true;
			}

			const bool outerLayer = config.outerWidth > 0.0f && config.outerGain > 0.0f;
			const int layerCount = outerLayer ? 2 : 1;

			// Contiguous runs of usable points; each run is its own strip.
			std::size_t runStart = 0;
			while (runStart < count)
			{
				while (runStart < count && !(valid[runStart] && sideValid[runStart]))
				{
					++runStart;
				}
				std::size_t runEnd = runStart;
				while (runEnd < count && valid[runEnd] && sideValid[runEnd])
				{
					++runEnd;
				}
				const std::size_t runCount = runEnd - runStart;
				if (runCount >= 2)
				{
					const double arcFirst = polyline[runStart].arc;
					const double arcLast = polyline[runEnd - 1].arc;
					const double arcSpan = arcLast - arcFirst;
					for (int layer = 0; layer < layerCount; ++layer)
					{
						const bool outer = layer == 1;
						const double layerWidthFactor = outer ? static_cast<double>(config.outerWidth) : 1.0;
						const double layerGain = outer ? static_cast<double>(config.outerGain) : 1.0;
						// Fade over three quarters of a nominal layer width. Bounding the length
						// by half the segment also keeps a two-point trail visible.
						const double capLength = std::min(segmentLength * 0.5,
							0.75 * static_cast<double>(config.width) * spatialScale * layerWidthFactor);
						std::vector<RibbonVertex> runVertices{};
						runVertices.reserve(runCount * 2);
						bool finite = true;
						for (std::size_t i = runStart; i < runEnd && finite; ++i)
						{
							const ShapedPoint& shapedPoint = shaped[i];
							const double halfWidth = shapedPoint.halfWidth * layerWidthFactor;
							const Vec3 left = shapedPoint.point.position + shapedPoint.side * halfWidth;
							const Vec3 right = shapedPoint.point.position - shapedPoint.side * halfWidth;
							const float u = arcSpan > 1e-12
								? static_cast<float>(clampDouble((shapedPoint.point.arc - arcFirst) / arcSpan, 0.0, 1.0))
								: 0.0f;
							const Vec3 color = shapedPoint.linearColor * layerGain;
							RibbonVertex leftVertex{};
							RibbonVertex rightVertex{};
							appendFloat3(leftVertex.position, left);
							appendFloat3(rightVertex.position, right);
							appendFloat3(leftVertex.linearColor, color);
							appendFloat3(rightVertex.linearColor, color);
							leftVertex.uv[0] = u;
							leftVertex.uv[1] = 0.0f;
							rightVertex.uv[0] = u;
							rightVertex.uv[1] = 1.0f;
							leftVertex.ageNormalized = shapedPoint.point.ageNormalized;
							rightVertex.ageNormalized = shapedPoint.point.ageNormalized;
							leftVertex.coverage = shapedPoint.coverage;
							rightVertex.coverage = shapedPoint.coverage;
							const double arc = shapedPoint.point.arc;
							leftVertex.endDistance[0] = rightVertex.endDistance[0] =
								static_cast<float>(arc / capLength);
							leftVertex.endDistance[1] = rightVertex.endDistance[1] =
								static_cast<float>((segmentLength - arc) / capLength);
							finite = finiteFloat3(leftVertex.position) && finiteFloat3(rightVertex.position) &&
								finiteFloat3(leftVertex.linearColor) && finiteFloat3(rightVertex.linearColor) &&
								std::isfinite(u) && std::isfinite(leftVertex.endDistance[0])
								&& std::isfinite(leftVertex.endDistance[1]);
							runVertices.push_back(leftVertex);
							runVertices.push_back(rightVertex);
						}
						if (!finite)
						{
							++stats.nonFiniteSkipped;
							++stats.dropped;
							continue;
						}
						const std::uint32_t baseVertex = static_cast<std::uint32_t>(packet.ribbonVertices.size());
						const std::uint32_t firstIndex = static_cast<std::uint32_t>(packet.ribbonIndices.size());
						const std::uint32_t vertexCount = static_cast<std::uint32_t>(runVertices.size());
						packet.ribbonVertices.insert(packet.ribbonVertices.end(), runVertices.begin(), runVertices.end());
						for (std::uint32_t i = 0; i + 1 < static_cast<std::uint32_t>(runCount); ++i)
						{
							const std::uint32_t a = baseVertex + i * 2;
							const std::uint32_t b = a + 1;
							const std::uint32_t c = a + 2;
							const std::uint32_t d = a + 3;
							packet.ribbonIndices.push_back(a);
							packet.ribbonIndices.push_back(b);
							packet.ribbonIndices.push_back(c);
							packet.ribbonIndices.push_back(b);
							packet.ribbonIndices.push_back(d);
							packet.ribbonIndices.push_back(c);
						}
						const std::uint32_t indexCount = static_cast<std::uint32_t>(packet.ribbonIndices.size()) - firstIndex;
						DrawRange range{};
						range.firstIndex = firstIndex;
						range.indexCount = indexCount;
						range.baseVertex = baseVertex;
						range.effectIndex = effectIndex;
						range.layer = static_cast<std::uint32_t>(layer);
						packet.ribbonRanges.push_back(range);
						stats.ribbonVertices += static_cast<int>(vertexCount);
						stats.ribbonTriangles += static_cast<int>(indexCount / 3u);
						++stats.ribbonLayers;
					}
				}
				else if (runCount == 1)
				{
					++stats.dropped;
				}
				runStart = runEnd + 1;
			}
		}

		// Core + spark sprite instances of one visible effect. The core may keep
		// a small pixel-size floor (faded with coverage so width still reaches
		// zero at end of life); sparks use their world radius as-is.
		void emitSprites(
			const EffectSnapshot& effect,
			std::uint32_t effectIndex,
			const ViewInput& view,
			const glm::dmat4& viewMatrix,
			const GLframework::VisibilityView& visibility,
			ViewPacket& packet,
			ViewBuildStats& stats
		)
		{
			(void)effectIndex;
			const EffectRecipe& recipe = *effect.recipe;
			const double intensity = static_cast<double>(recipe.intensity) * static_cast<double>(effect.intensity);

			if (recipe.core.has_value() && effect.coreActive)
			{
				const CoreConfig& config = *recipe.core;
				const Vec3 center = effect.corePosition;
				const double baseRadius = static_cast<double>(effect.coreRadius);
				if (!center.finite() || !std::isfinite(baseRadius) || baseRadius <= 0.0)
				{
					++stats.nonFiniteSkipped;
					++stats.dropped;
				}
				else
				{
					const float age = clampFloat(effect.coreAgeNormalized, 0.0f, 1.0f);
					const float coverage = clampFloat(recipe.radiance.evaluate(age), 0.0f, 1.0f);
					const Vec3 baseColor = recipe.color.evaluate(age);
					const double scale = std::max(0.0, intensity * static_cast<double>(effect.coreRadianceScale));
					const Vec3 linearColor = baseColor * scale;
					double radius = baseRadius;
					bool wppUsable = false;
					const double wpp = worldPerPixel(
						view.projection,
						view.orthographic,
						view.viewportHeight,
						viewDepth(viewMatrix, center),
						wppUsable);
					if (wppUsable)
					{
						if (config.minPixels > 0.0f)
						{
							// The pixel floor fades with coverage so it never keeps
							// a dead core alive at full width.
							const double floorRadius = 0.5 * static_cast<double>(config.minPixels) * wpp * static_cast<double>(coverage);
							radius = std::max(radius, floorRadius);
						}
						if (config.maxPixels > 0.0f)
						{
							radius = std::min(radius, 0.5 * static_cast<double>(config.maxPixels) * wpp);
						}
					}
					if (!linearColor.finite() || !std::isfinite(radius) || radius <= 1e-9)
					{
						++stats.nonFiniteSkipped;
						++stats.dropped;
					}
					else if (!visibility.intersectsSphere(
						glm::vec3(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z)),
						static_cast<float>(radius)))
					{
						++stats.dropped;
					}
					else
					{
						SpriteInstance sprite{};
						appendFloat3(sprite.center, center);
						sprite.worldRadius = static_cast<float>(radius);
						appendFloat3(sprite.linearColor, linearColor);
						sprite.coverage = coverage;
						sprite.rotationRadians = 0.0f;
						sprite.primitive = static_cast<std::uint32_t>(SpritePrimitive::Core);
						bool finite = finiteFloat3(sprite.center) && finiteFloat3(sprite.linearColor) &&
							std::isfinite(sprite.worldRadius) && std::isfinite(sprite.coverage);
						if (finite)
						{
							packet.sprites.push_back(sprite);
							++stats.spriteInstances;
						}
						else
						{
							++stats.dropped;
						}
					}
				}
			}

			if (recipe.sparks.has_value())
			{
				for (const ParticleSnapshot& particle : effect.particles)
				{
					if (!particle.position.finite() || !std::isfinite(particle.radius) || particle.radius <= 0.0f)
					{
						++stats.nonFiniteSkipped;
						++stats.dropped;
						continue;
					}
					const float age = clampFloat(particle.ageNormalized, 0.0f, 1.0f);
					const float coverage = clampFloat(recipe.radiance.evaluate(age), 0.0f, 1.0f);
					const Vec3 baseColor = recipe.color.evaluate(age);
					const double scale = std::max(0.0, intensity * static_cast<double>(particle.radianceScale));
					const Vec3 linearColor = baseColor * scale;
					if (!linearColor.finite())
					{
						++stats.nonFiniteSkipped;
						++stats.dropped;
						continue;
					}
					const glm::vec3 sphereCenter(
						static_cast<float>(particle.position.x),
						static_cast<float>(particle.position.y),
						static_cast<float>(particle.position.z));
					if (!visibility.intersectsSphere(sphereCenter, particle.radius))
					{
						++stats.dropped;
						continue;
					}
					SpriteInstance sprite{};
					appendFloat3(sprite.center, particle.position);
					sprite.worldRadius = particle.radius;
					appendFloat3(sprite.linearColor, linearColor);
					sprite.coverage = coverage;
					const double angle = 2.0 * kPi * hash01(
						static_cast<double>(particle.particleIndex) * 0.754877 +
						static_cast<double>(effect.seed) * 0.371 +
						0.13);
					sprite.rotationRadians = static_cast<float>(angle);
					sprite.primitive = static_cast<std::uint32_t>(SpritePrimitive::Spark);
					const bool finite = finiteFloat3(sprite.center) && finiteFloat3(sprite.linearColor) &&
						std::isfinite(sprite.worldRadius) && std::isfinite(sprite.coverage) &&
						std::isfinite(sprite.rotationRadians);
					if (finite)
					{
						packet.sprites.push_back(sprite);
						++stats.spriteInstances;
					}
					else
					{
						++stats.dropped;
					}
				}
			}
		}

		struct BoundsAccumulator
		{
			bool hasAny{ false };
			Vec3 minimum{};
			Vec3 maximum{};

			void expand(const Vec3& center, double radius)
			{
				const Vec3 low = center - Vec3(radius, radius, radius);
				const Vec3 high = center + Vec3(radius, radius, radius);
				if (!hasAny)
				{
					minimum = low;
					maximum = high;
					hasAny = true;
					return;
				}
				minimum.x = std::min(minimum.x, low.x);
				minimum.y = std::min(minimum.y, low.y);
				minimum.z = std::min(minimum.z, low.z);
				maximum.x = std::max(maximum.x, high.x);
				maximum.y = std::max(maximum.y, high.y);
				maximum.z = std::max(maximum.z, high.z);
			}
		};

		// Conservative world bounds of one effect (design 02 §4): every history
		// point inflated by the largest possible half width (width, noise,
		// outer layer, pixel floor at the near depth), core by its radius and
		// pixel floor, particles by their radius. Returns false when bounds
		// cannot be estimated reliably; the effect is then kept (never culled).
		bool computeEffectBounds(
			const EffectSnapshot& effect,
			const ViewInput& view,
			double maxWppNear,
			GLframework::WorldBounds& bounds
		)
		{
			const EffectRecipe& recipe = *effect.recipe;
			BoundsAccumulator accumulator{};

			if (recipe.ribbon.has_value() && effect.started)
			{
				const RibbonConfig& config = *recipe.ribbon;
				const double spatialScale = (std::isfinite(effect.spatialScale) && effect.spatialScale > 0.0f)
					? static_cast<double>(effect.spatialScale)
					: 1.0;
				const double layerFactor = std::max(1.0, static_cast<double>(config.outerWidth));
				const double floorHalf = maxWppNear > 0.0 ? 0.5 * static_cast<double>(config.minPixels) * maxWppNear : 0.0;
				const double halfMax = 0.5 * static_cast<double>(config.width) * spatialScale *
					(1.0 + static_cast<double>(config.noise)) * layerFactor + floorHalf;
				if (!std::isfinite(halfMax))
				{
					return false;
				}
				for (const CenterlinePoint& sample : effect.centerline)
				{
					if (!sample.position.finite())
					{
						return false;
					}
					accumulator.expand(sample.position, halfMax);
				}
			}

			if (recipe.core.has_value() && effect.coreActive)
			{
				if (!effect.corePosition.finite() || !std::isfinite(effect.coreRadius) || effect.coreRadius < 0.0f)
				{
					return false;
				}
				const double floorRadius = maxWppNear > 0.0
					? 0.5 * static_cast<double>(recipe.core->minPixels) * maxWppNear
					: 0.0;
				accumulator.expand(effect.corePosition, static_cast<double>(effect.coreRadius) + floorRadius);
			}

			if (recipe.sparks.has_value())
			{
				for (const ParticleSnapshot& particle : effect.particles)
				{
					if (!particle.position.finite() || !std::isfinite(particle.radius) || particle.radius < 0.0f)
					{
						return false;
					}
					accumulator.expand(particle.position, static_cast<double>(particle.radius));
				}
			}

			if (!accumulator.hasAny)
			{
				return false;
			}
			bounds.minimum = glm::vec3(
				static_cast<float>(accumulator.minimum.x),
				static_cast<float>(accumulator.minimum.y),
				static_cast<float>(accumulator.minimum.z));
			bounds.maximum = glm::vec3(
				static_cast<float>(accumulator.maximum.x),
				static_cast<float>(accumulator.maximum.y),
				static_cast<float>(accumulator.maximum.z));
			return std::isfinite(bounds.minimum.x) && std::isfinite(bounds.minimum.y) && std::isfinite(bounds.minimum.z) &&
				std::isfinite(bounds.maximum.x) && std::isfinite(bounds.maximum.y) && std::isfinite(bounds.maximum.z);
		}

		// Smooth presentation (design 10 §2): builds the temporary draw copy of
		// one effect for a continuous anchor at u.
		//   * history samples later than u are skipped (they have not happened
		//     yet at the presentation time);
		//   * a sample at the same time as u is replaced in place by the anchor
		//     values (one sample per tick, never duplicated);
		//   * otherwise the anchor is appended as the head, carrying its own
		//     segment id, so a different segment starts a new strip and a single
		//     point never connects back to the previous segment or to the
		//     origin;
		//   * the core follows the same anchor (position and multipliers);
		//     coreActive stays the authoritative snapshot value, so a draining
		//     effect at the end tick keeps no bright core.
		// The source snapshot is only read.
		void applySmoothAnchor(const EffectSnapshot& source, const SmoothAnchor& anchor, Tick snapshotTick,
			EffectSnapshot& out)
		{
			constexpr double kSameTimeEpsilon = 1e-6;
			out = source;
			out.centerline.clear();
			out.centerline.reserve(source.centerline.size() + 1u);
			bool replaced = false;
			for (const CenterlinePoint& sample : source.centerline)
			{
				const double sampleTick = static_cast<double>(sample.tick);
				if (sampleTick > anchor.u + kSameTimeEpsilon)
				{
					continue;
				}
				if (std::abs(sampleTick - anchor.u) < kSameTimeEpsilon)
				{
					if (replaced)
					{
						continue;
					}
					CenterlinePoint point = sample;
					point.position = anchor.position;
					point.arcLength = anchor.arcLength;
					point.emitScale = anchor.emitScale;
					point.radianceScale = anchor.radianceScale;
					point.segmentId = anchor.segmentId;
					out.centerline.push_back(point);
					replaced = true;
					continue;
				}
				out.centerline.push_back(sample);
			}
			if (!replaced)
			{
				// The head is the anchor itself. Its tick is the snapshot tick
				// so the head has age 0 in the existing age-clip path; the
				// anchor is only active inside [emitTick, endTick], so the
				// snapshot tick is the authoritative integer tick of the frame.
				CenterlinePoint head{};
				head.tick = snapshotTick;
				head.position = anchor.position;
				head.arcLength = anchor.arcLength;
				head.emitScale = anchor.emitScale;
				head.radianceScale = anchor.radianceScale;
				head.segmentId = anchor.segmentId;
				out.centerline.push_back(head);
			}
			out.corePosition = anchor.position;
			out.coreEmitScale = anchor.emitScale;
			out.coreRadianceScale = anchor.radianceScale;
		}
	}

	Result<ViewPacket> buildView(const WorldSnapshot& frame, const ViewInput& view)
	{
		ViewPacket packet{};
		packet.sceneGeneration = view.sceneGeneration;
		packet.frameId = view.frameId;
		packet.viewId = view.viewId;
		packet.sourceTick = frame.tick;
		packet.view = view.view;
		packet.projection = view.projection;
		packet.orthographic = view.orthographic;
		packet.viewportWidth = view.viewportWidth;
		packet.viewportHeight = view.viewportHeight;

		// Zero / negative viewport: empty packet, no division by size at all.
		if (view.viewportWidth <= 0 || view.viewportHeight <= 0)
		{
			packet.valid = false;
			packet.viewportWidth = 0;
			packet.viewportHeight = 0;
			return Result<ViewPacket>::success(std::move(packet));
		}

		if (!finiteMatrix(view.view) || !finiteMatrix(view.projection) ||
			!view.cameraPosition.finite() || !view.cameraRight.finite() || !view.cameraUp.finite() ||
			!std::isfinite(view.nearClip))
		{
			return Result<ViewPacket>::failure(makeError(
				ErrorCode::InvalidField,
				"viewBuilder",
				"viewInput",
				"view input contains non-finite values"));
		}

		if (frame.sessionGeneration != view.sceneGeneration)
		{
			return Result<ViewPacket>::failure(makeError(
				ErrorCode::StalePacket,
				"viewBuilder",
				"sceneGeneration",
				"snapshot generation does not match the view generation"));
		}

		ViewBuildStats stats{};
		const glm::dmat4 viewMatrix = toDoubleMatrix(view.view);
		const glm::mat4 viewProjection = view.projection * view.view;
		const GLframework::VisibilityView visibility(viewProjection);
		const CameraBasis basis = cameraBasisFromView(view.view);
		const double maxWppNear = worldPerPixelAtNear(view.projection, view.orthographic, view.viewportHeight, view.nearClip);
		const bool clipEnabled = view.orthographic ? (view.nearClip > 1e-4f) : true;
		const double clipDepth = std::max(1e-4, static_cast<double>(view.nearClip));

		for (std::size_t index = 0; index < frame.effects.size(); ++index)
		{
			const EffectSnapshot& stored = frame.effects[index];
			if (!stored.recipe || !stored.started)
			{
				continue;
			}
			++stats.activeEffects;

			// Smooth presentation (design 10 §2): the anchored effect is drawn
			// from a temporary copy whose history is clipped to u, whose
			// same-time sample is replaced by the anchor and whose head is the
			// anchor point. The frozen snapshot and every other effect stay
			// untouched, so two views of the same frame never write into each
			// other or into the simulation state.
			EffectSnapshot smoothCopy{};
			const EffectSnapshot* effectPtr = &stored;
			if (view.smoothAnchor.active && stored.id == view.smoothAnchor.effectId)
			{
				applySmoothAnchor(stored, view.smoothAnchor, frame.tick, smoothCopy);
				effectPtr = &smoothCopy;
			}
			const EffectSnapshot& effect = *effectPtr;

			GLframework::WorldBounds bounds{};
			const bool reliableBounds = computeEffectBounds(effect, view, maxWppNear, bounds);
			if (reliableBounds && !visibility.intersects(bounds))
			{
				++stats.culledEffects;
				continue;
			}
			++stats.visibleEffects;
			stats.historyPoints += static_cast<int>(effect.centerline.size());
			stats.liveParticles += static_cast<int>(effect.particles.size());

			const std::uint32_t effectIndex = static_cast<std::uint32_t>(index);
			if (effect.recipe->ribbon.has_value())
			{
				const RibbonConfig& config = *effect.recipe->ribbon;
				const int maxPoints = std::max(2, std::min(config.maxPoints, static_cast<int>(kRibbonMaxPointsPerLayer)));
				std::vector<RibbonSegment> segments = collectRibbonSegments(effect, frame.tick, maxPoints, stats);
				applyPointBudget(segments, maxPoints, stats);
				for (const RibbonSegment& segment : segments)
				{
					const std::vector<std::vector<WorkPoint>> polylines =
						clipPolylineToNearPlane(segment.points, viewMatrix, clipDepth, clipEnabled);
					for (const std::vector<WorkPoint>& polyline : polylines)
					{
						emitRibbonPolyline(
							polyline,
							segment.length,
							effect,
							config,
							view,
							basis,
							viewMatrix,
							packet,
							stats,
							effectIndex);
					}
				}
			}
			emitSprites(effect, effectIndex, view, viewMatrix, visibility, packet, stats);
		}

		packet.valid = !packet.ribbonVertices.empty() || !packet.sprites.empty();
		packet.stats = stats;
		return Result<ViewPacket>::success(std::move(packet));
	}
}
