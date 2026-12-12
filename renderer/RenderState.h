#pragma once

namespace GLframework
{
	class Material;

	namespace RenderState
	{
		// Drops the redundant-state-change cache; call at the start of a pass that
		// may have touched GL state outside these helpers.
		void invalidateCache();
		void applyMaterialState(const Material& material);
		void applyDepthState(const Material& material);
		void applyPolygonOffsetState(const Material& material);
		void applyStencilState(const Material& material);
		void applyColorBlendState(const Material& material);
		void applyFaceCullingState(const Material& material);
	}
}
