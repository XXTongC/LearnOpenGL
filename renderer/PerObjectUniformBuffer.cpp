#include "PerObjectUniformBuffer.h"

#include <glad/glad.h>

#include <cstddef>

namespace GLframework
{
	namespace
	{
		// std140 layout, see the matching GLSL declarations in shaders/pbr.
		struct PerObjectUniforms
		{
			glm::mat4 model{ 1.0f };
			glm::mat4 normal{ 1.0f };
			glm::vec4 cameraPositionOpacity{ 0.0f };
		};

		struct PerFrameUniforms
		{
			glm::mat4 view{ 1.0f };
			glm::mat4 projection{ 1.0f };
		};

		constexpr unsigned int ObjectBinding = 0;
		constexpr unsigned int FrameBinding = 1;
	}

	PerObjectUniformBuffer& PerObjectUniformBuffer::getInstance()
	{
		static PerObjectUniformBuffer instance;
		return instance;
	}

	void PerObjectUniformBuffer::ensureInitialized()
	{
		if (mInitialized)
		{
			return;
		}

		glGenBuffers(1, &mObjectBuffer);
		glBindBuffer(GL_UNIFORM_BUFFER, mObjectBuffer);
		glBufferData(GL_UNIFORM_BUFFER, sizeof(PerObjectUniforms), nullptr, GL_DYNAMIC_DRAW);
		glBindBufferBase(GL_UNIFORM_BUFFER, ObjectBinding, mObjectBuffer);

		glGenBuffers(1, &mFrameBuffer);
		glBindBuffer(GL_UNIFORM_BUFFER, mFrameBuffer);
		glBufferData(GL_UNIFORM_BUFFER, sizeof(PerFrameUniforms), nullptr, GL_DYNAMIC_DRAW);
		glBindBufferBase(GL_UNIFORM_BUFFER, FrameBinding, mFrameBuffer);

		glBindBuffer(GL_UNIFORM_BUFFER, 0);
		mInitialized = true;
	}

	void PerObjectUniformBuffer::uploadFrame(const glm::mat4& view, const glm::mat4& projection)
	{
		ensureInitialized();

		PerFrameUniforms frame;
		frame.view = view;
		frame.projection = projection;

		glBindBuffer(GL_UNIFORM_BUFFER, mFrameBuffer);
		glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(frame), &frame);
		glBindBuffer(GL_UNIFORM_BUFFER, 0);
	}

	void PerObjectUniformBuffer::uploadObject(
		const glm::mat4& model,
		const glm::mat3& normal,
		const glm::vec3& cameraPosition,
		float opacity
	)
	{
		ensureInitialized();

		PerObjectUniforms object;
		object.model = model;
		object.normal = glm::mat4(1.0f);
		object.normal[0] = glm::vec4(normal[0], 0.0f);
		object.normal[1] = glm::vec4(normal[1], 0.0f);
		object.normal[2] = glm::vec4(normal[2], 0.0f);
		object.cameraPositionOpacity = glm::vec4(cameraPosition, opacity);

		glBindBuffer(GL_UNIFORM_BUFFER, mObjectBuffer);
		glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(object), &object);
		glBindBuffer(GL_UNIFORM_BUFFER, 0);
	}
}
