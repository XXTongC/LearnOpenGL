#pragma once
#include "core.h"
#include <string>
#include <unordered_map>
namespace GLframework
{
	class Shader
	{
	public:
		Shader(const char* vertexPath,const char* fragmentPath);
		explicit Shader(const char* computePath);
		~Shader();
		GLuint getProgram() const;
		void setFloat(const std::string& name, float value);
		void setInt(const std::string& name, int value);
		void setVector3(const std::string& name, float x, float y, float z);
		void setVector3(const std::string& name, const float* values);
		void setVector3(const std::string& name, glm::vec3 vec);
		void setMat4(const std::string& name, const glm::mat4 values);
		void setMat4Array(const std::string& name, const glm::mat4 values[],int count);
		void setMat3(const std::string& name, const glm::mat3 values);
		void setFloatArray(const std::string& name, float* value, int count);
		std::string loadShader(const std::string& filePath);
		void begin();	
		void end();		
	private:
		GLuint mProgram{ 0 };
		GLint uniformLocation(const std::string& name);
		std::unordered_map<std::string, GLint> mUniformLocations;

		// Last uploaded value per location: re-sending an unchanged uniform is a
		// driver round trip we can skip (per-object matrices still differ, but
		// pass-level constants and repeated material knobs do not).
		std::unordered_map<GLint, float> mFloatValues;
		std::unordered_map<GLint, int> mIntValues;
		std::unordered_map<GLint, glm::vec3> mVectorValues;
		std::unordered_map<GLint, glm::mat4> mMatrix4Values;
		std::unordered_map<GLint, glm::mat3> mMatrix3Values;

		void checkShaderErrors(GLuint target, const std::string& type, const std::string& context);
	};
}
