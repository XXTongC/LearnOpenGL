#pragma once
#include "core.h"
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
namespace GLframework
{
	class Shader
	{
	public:
		Shader(const char* vertexPath,const char* fragmentPath);
		explicit Shader(const char* computePath);
		~Shader();
		GLuint getProgram() const;
		// OPT-03: uniform names are passed as string_view. Literal names, char
		// buffers and std::string temporaries all convert without a heap copy on
		// the lookup path; the location map is only keyed by std::string entries
		// it owns (on a miss), so temporary names can never dangle.
		void setFloat(std::string_view name, float value);
		void setInt(std::string_view name, int value);
		void setVector3(std::string_view name, float x, float y, float z);
		void setVector3(std::string_view name, const float* values);
		void setVector3(std::string_view name, glm::vec3 vec);
		void setMat4(std::string_view name, const glm::mat4& values);
		void setMat4Array(std::string_view name, const glm::mat4 values[],int count);
		void setMat3(std::string_view name, const glm::mat3& values);
		void setFloatArray(std::string_view name, const float* value, int count);
		std::string loadShader(const std::string& filePath);
		void begin();	
		void end();		
	private:
		GLuint mProgram{ 0 };
		struct StringHash
		{
			using is_transparent = void;
			std::size_t operator()(std::string_view value) const noexcept
			{
				return std::hash<std::string_view>{}(value);
			}
		};
		GLint uniformLocation(std::string_view name);
		std::unordered_map<std::string, GLint, StringHash, std::equal_to<>> mUniformLocations;

		// Last uploaded value per location: re-sending an unchanged uniform is a
		// driver round trip we can skip (per-object matrices still differ, but
		// pass-level constants and repeated material knobs do not).
		std::unordered_map<GLint, float> mFloatValues;
		std::unordered_map<GLint, int> mIntValues;
		std::unordered_map<GLint, glm::vec3> mVectorValues;
		std::unordered_map<GLint, glm::mat4> mMatrix4Values;
		std::unordered_map<GLint, glm::mat3> mMatrix3Values;

		// OPT-03: array uniforms (cascade layers, light matrices, point-shadow
		// arrays, instanced matrices) are compared with the last uploaded block
		// (location + count + content) and skipped when unchanged. Arrays are
		// dynamic state, so nothing is cached across relinks; Shader never
		// relinks its program after construction, and each Shader owns its
		// program, so the cache stays valid for the object's lifetime.
		std::unordered_map<GLint, std::vector<float>> mFloatArrayValues;
		std::unordered_map<GLint, std::vector<glm::mat4>> mMatrix4ArrayValues;

		void checkShaderErrors(GLuint target, const std::string& type, const std::string& context);
	};
}
