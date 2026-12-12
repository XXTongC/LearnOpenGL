#include "RenderState.h"

#include "core.h"
#include "material.h"

namespace
{
	// Per-draw GL state application is one of the most expensive parts of the
	// submission path: without a cache every mesh re-sends ~12 glEnable/glDepth*
	// calls even when the previous mesh used the same material. The cache mirrors
	// the "redundant state change filtering" every production renderer does; it is
	// invalidated at the start of each pass in case a pass touched GL directly.
	struct MaterialStateCache
	{
		int depthTest{ -1 };
		GLenum depthFunc{ 0 };
		int depthMask{ -1 };

		int polygonOffset{ -1 };
		GLenum polygonOffsetType{ 0 };
		float polygonFactor{ 0.0f };
		float polygonUnit{ 0.0f };

		int stencil{ -1 };
		GLenum sFail{ 0 };
		GLenum zFail{ 0 };
		GLenum zPass{ 0 };
		GLuint stencilMask{ 0 };
		GLenum stencilFunc{ 0 };
		GLint stencilRef{ 0 };
		GLuint stencilFuncMask{ 0 };

		int blend{ -1 };
		GLenum sFactor{ 0 };
		GLenum dFactor{ 0 };

		int cull{ -1 };
		GLenum frontFace{ 0 };
		GLenum cullFace{ 0 };
	};

	MaterialStateCache gStateCache;
}

void GLframework::RenderState::invalidateCache()
{
	gStateCache = MaterialStateCache{};
}

void GLframework::RenderState::applyMaterialState(const Material& material)
{
	applyDepthState(material);
	applyPolygonOffsetState(material);
	applyStencilState(material);
	applyColorBlendState(material);
	applyFaceCullingState(material);
}

void GLframework::RenderState::applyDepthState(const Material& material)
{
	const int depthTest = material.getDepthTest() ? 1 : 0;
	if (gStateCache.depthTest != depthTest)
	{
		if (depthTest != 0)
		{
			glEnable(GL_DEPTH_TEST);
		}
		else
		{
			glDisable(GL_DEPTH_TEST);
		}
		gStateCache.depthTest = depthTest;
	}

	if (depthTest != 0 && gStateCache.depthFunc != material.getDepthFunc())
	{
		glDepthFunc(material.getDepthFunc());
		gStateCache.depthFunc = material.getDepthFunc();
	}

	const int depthMask = material.getDepthWrite() ? 1 : 0;
	if (gStateCache.depthMask != depthMask)
	{
		glDepthMask(depthMask != 0 ? GL_TRUE : GL_FALSE);
		gStateCache.depthMask = depthMask;
	}
}

void GLframework::RenderState::applyPolygonOffsetState(const Material& material)
{
	const int enabled = material.getPolygonOffsetState() ? 1 : 0;
	if (gStateCache.polygonOffset != enabled)
	{
		if (enabled != 0)
		{
			glEnable(material.getPolygonOffsetType());
		}
		else
		{
			glDisable(GL_POLYGON_OFFSET_FILL);
			glDisable(GL_POLYGON_OFFSET_LINE);
		}
		gStateCache.polygonOffset = enabled;
	}

	if (enabled != 0)
	{
		if (gStateCache.polygonOffsetType != material.getPolygonOffsetType())
		{
			glEnable(material.getPolygonOffsetType());
			gStateCache.polygonOffsetType = material.getPolygonOffsetType();
		}
		if (gStateCache.polygonFactor != material.getFactor() || gStateCache.polygonUnit != material.getUnit())
		{
			glPolygonOffset(material.getFactor(), material.getUnit());
			gStateCache.polygonFactor = material.getFactor();
			gStateCache.polygonUnit = material.getUnit();
		}
	}
}

void GLframework::RenderState::applyStencilState(const Material& material)
{
	const int enabled = material.getStencilState() ? 1 : 0;
	if (gStateCache.stencil != enabled)
	{
		if (enabled != 0)
		{
			glEnable(GL_STENCIL_TEST);
		}
		else
		{
			glDisable(GL_STENCIL_TEST);
		}
		gStateCache.stencil = enabled;
	}

	if (enabled == 0)
	{
		return;
	}

	if (gStateCache.sFail != material.getSFail() || gStateCache.zFail != material.getZFail() || gStateCache.zPass != material.getZPass())
	{
		glStencilOp(material.getSFail(), material.getZFail(), material.getZPass());
		gStateCache.sFail = material.getSFail();
		gStateCache.zFail = material.getZFail();
		gStateCache.zPass = material.getZPass();
	}
	if (gStateCache.stencilMask != material.getStencilMask())
	{
		glStencilMask(material.getStencilMask());
		gStateCache.stencilMask = material.getStencilMask();
	}
	if (gStateCache.stencilFunc != material.getStencilFunc() || gStateCache.stencilRef != material.getStencilRef() || gStateCache.stencilFuncMask != material.getStencilFuncMask())
	{
		glStencilFunc(material.getStencilFunc(), material.getStencilRef(), material.getStencilFuncMask());
		gStateCache.stencilFunc = material.getStencilFunc();
		gStateCache.stencilRef = material.getStencilRef();
		gStateCache.stencilFuncMask = material.getStencilFuncMask();
	}
}

void GLframework::RenderState::applyColorBlendState(const Material& material)
{
	const int enabled = material.getColorBlendState() ? 1 : 0;
	if (gStateCache.blend != enabled)
	{
		if (enabled != 0)
		{
			glEnable(GL_BLEND);
		}
		else
		{
			glDisable(GL_BLEND);
		}
		gStateCache.blend = enabled;
	}

	if (enabled != 0 && (gStateCache.sFactor != material.getSFactor() || gStateCache.dFactor != material.getDFactor()))
	{
		glBlendFunc(material.getSFactor(), material.getDFactor());
		gStateCache.sFactor = material.getSFactor();
		gStateCache.dFactor = material.getDFactor();
	}
}

void GLframework::RenderState::applyFaceCullingState(const Material& material)
{
	const int enabled = material.getFaceCullingState() ? 1 : 0;
	if (gStateCache.cull != enabled)
	{
		if (enabled != 0)
		{
			glEnable(GL_CULL_FACE);
		}
		else
		{
			glDisable(GL_CULL_FACE);
		}
		gStateCache.cull = enabled;
	}

	if (enabled == 0)
	{
		return;
	}

	if (gStateCache.frontFace != material.getFrontFace())
	{
		glFrontFace(material.getFrontFace());
		gStateCache.frontFace = material.getFrontFace();
	}
	if (gStateCache.cullFace != material.getCullFace())
	{
		glCullFace(material.getCullFace());
		gStateCache.cullFace = material.getCullFace();
	}
}
