#pragma once
#include "core.h"
#include "shader.h"
#include <vector>
// GLframework::Shader shader;

namespace GLframework
{
	class Geometry
	{
	private:
		GLuint mVao{ 0 };
		GLuint mPosVbo{ 0 };
		GLuint mUvVbo{ 0 };
		GLuint mColorVbo{ 0 };
		GLuint mNormalVbo{ 0 };
		GLuint mTangentVbo{ 0 };

		GLuint mEbo{ 0 };
		GLsizei mIndicesCount{ 0 };
		// P2-3: imported/procedural geometries built from a CPU buffer know their
		// vertex count; the scene-asset resolver compares it against a second
		// import of the same file without keeping another copy of the positions.
		GLsizei mVertexCount{ 0 };
		std::shared_ptr<GLframework::Shader> mShader = nullptr;
		std::string mSourceRecipe{};

		void ensureBounds() const;
		void initializeBounds(const float* positions, size_t count);
		void initializeBounds(const std::vector<float>& positions) { initializeBounds(positions.data(), positions.size()); }
		bool mHasPositionBounds{ false };

		mutable bool mBoundsReady{ false };
		mutable glm::vec3 mBoundsMin{ 0.0f };
		mutable glm::vec3 mBoundsMax{ 0.0f };

	public:
		Geometry(std::shared_ptr<GLframework::Shader> shader) { mShader = shader; }
		Geometry(
			std::shared_ptr<GLframework::Shader> shader,
			const std::vector<float>& positions,
			const std::vector<float>& normals,
			const std::vector<float>& uvs,
			const std::vector<unsigned int>& indices
		);
		Geometry(
			std::shared_ptr<GLframework::Shader> shader,
			const std::vector<float>& positions,
			const std::vector<float>& normals,
			const std::vector<float>& uvs,
			const std::vector<float>& colors,
			const std::vector<unsigned int>& indices
		);
		Geometry(
			std::shared_ptr<GLframework::Shader> shader,
			const std::vector<float>& positions,
			const std::vector<float>& normals,
			const std::vector<float>& uvs,
			const std::vector<unsigned int>& indices,
			const std::vector<float>& tangents
		);
		~Geometry();

		static std::shared_ptr<Geometry> createBox(
			std::shared_ptr<GLframework::Shader> shader,
			float length,
			float width,
			float height
		);
		//static Geometry* createBox(float length, float width, float height);
		static std::shared_ptr<Geometry> createSphere(
			std::shared_ptr< GLframework::Shader> shader,
			float radius,
			int mLatitude = 360,
			int mLong = 180
		);
		// Lumpy boulder used by the asteroid belt: a sphere whose vertices are
		// pushed along their direction by a deterministic noise field, so the
		// same (seed, radius) always yields the same rock. Normals stay radial,
		// which reads as smooth-shaded rubble at belt distances.
		static std::shared_ptr<Geometry> createIrregularSphere(
			std::shared_ptr<GLframework::Shader> shader,
			float radius,
			int latitude,
			int longitude,
			unsigned int seed,
			float lumpiness = 0.35f
		);
		// Flat annulus in the XZ plane (normal +Y), u runs across the radial
		// direction from the inner to the outer edge and v is constant 0.5, so
		// a radial strip texture (Saturn's ring alpha) maps straight onto it.
		// Torus around the Y axis (major radius |ringRadius|, tube radius
	// |tubeRadius|). Used for orbit guide lines so they read as a thin
	// three-dimensional tube from every viewpoint instead of a flat band.
	static std::shared_ptr<Geometry> createTorus(
		std::shared_ptr<Shader> shader,
		float ringRadius,
		float tubeRadius,
		int ringSegments = 256,
		int tubeSegments = 6
	);

	static std::shared_ptr<Geometry> createRing(
			std::shared_ptr<GLframework::Shader> shader,
			float innerRadius,
			float outerRadius,
			int segments = 128
		);
		static std::shared_ptr<Geometry> createPlane(
			std::shared_ptr<GLframework::Shader> shader,
			float width,
			float height
		);
		static std::shared_ptr<Geometry> createScreenPlane(
			std::shared_ptr<GLframework::Shader> shader
		);
		void setShader(std::shared_ptr<GLframework::Shader> shader);
		std::shared_ptr<Shader> getShader();
		GLuint getVao() const { return mVao; }
		GLuint getPositionBuffer() const { return mPosVbo; }
		GLuint getIndexBuffer() const { return mEbo; }
		GLuint getIndicesCount() const { return mIndicesCount; }
		GLsizei getVertexCount() const { return mVertexCount; }

		// Canonical description of the factory call that produced this geometry
		// (empty when it was created outside a known factory). The scene archive
		// uses it to write the geometry section without a global side table.
		void setSourceRecipe(const std::string& value);
		const std::string& getSourceRecipe() const;

		// Local-space (model-space) bounds of the position buffer. Computed lazily
		// once from the VBO and cached, so culling can use a stable AABB without
		// keeping a second CPU copy of every mesh's vertices.
		// Visibility never reads vertex buffers back from the GPU.
		bool hasPositionBounds() const { return mHasPositionBounds; }
		glm::vec3 getBoundsMin() const;
		glm::vec3 getBoundsMax() const;
		// FIX-3 / selection-design §6.4: warm the cached local bounds outside the
		// click path (resource-ready point) so a pick never has to perform the
		// lazy GPU readback. Safe to call repeatedly; a no-op once bounds are ready.
		void prepareBounds() const;


	};
}