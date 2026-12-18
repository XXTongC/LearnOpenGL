#include "shader.h"
#include "profileCounters.h"
#include "GL_ERROR_FIND.h"
#include <cstring>
#include <fstream>
#include <sstream>
#include <iostream>

std::string GLframework::Shader::loadShader(const std::string& filePath)
{
	std::ifstream file(filePath);
	if (!file.is_open())
	{
		std::cout << "Shader Load Error: unable to open file: " << filePath << std::endl;
		return {};
	}

	std::stringstream shaderStream;
	std::string line;
	while (std::getline(file,line))
	{
		// Resolve local shader includes relative to the current shader file.
		if(line.find("#include")!=std::string::npos)
		{
			auto start = line.find("\"");
			auto end = line.find_last_of("\"");
			if (start == std::string::npos || end == std::string::npos || end <= start)
			{
				std::cout << "Shader Include Error: invalid include syntax in file: " << filePath << std::endl;
				continue;
			}

			std::string includeFile = line.substr(start+1, end - start-1);

			auto lastSlashPosition = filePath.find_last_of("/\\");
			auto folder = lastSlashPosition == std::string::npos ? std::string{} : filePath.substr(0, lastSlashPosition + 1);
			auto totalPath = folder + includeFile;

			shaderStream<<loadShader(totalPath);
		}else
		{
			shaderStream << line << "\n";
		}
	}

	return shaderStream.str();


}


GLint GLframework::Shader::uniformLocation(std::string_view name)
{
	const auto found = mUniformLocations.find(name);
	if (found != mUniformLocations.end())
	{
		return found->second;
	}
	// OPT-03: only a miss needs a NUL-terminated copy (glGetUniformLocation has
	// no length parameter); the map owns the string for the object's lifetime,
	// so temporary names passed by callers never dangle.
	std::string ownedName(name);
	const GLint location = glGetUniformLocation(mProgram, ownedName.c_str());
	mUniformLocations.emplace(std::move(ownedName), location);
	return location;
}

void GLframework::Shader::setMat4Array(std::string_view name, const glm::mat4 values[], int count)
{
	const GLint location = uniformLocation(name);
	if (count <= 0 || values == nullptr)
	{
		return;
	}
	// OPT-03: skip the upload when the block is unchanged from the last one
	// sent for this location (cascade layers, light matrices, instance
	// matrices are identical across the per-group passes of a frame).
	auto& cached = mMatrix4ArrayValues[location];
	const std::size_t bytes = sizeof(glm::mat4) * static_cast<std::size_t>(count);
	if (cached.size() == static_cast<std::size_t>(count) && std::memcmp(cached.data(), values, bytes) == 0)
	{
		return;
	}
	cached.assign(values, values + count);
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniformMatrix4fv(location,count,GL_FALSE,glm::value_ptr(values[0])));
}

void GLframework::Shader::setFloatArray(std::string_view name, const float* value, int count)
{
	const GLint location = uniformLocation(name);
	if (count <= 0 || value == nullptr)
	{
		return;
	}
	auto& cached = mFloatArrayValues[location];
	const std::size_t bytes = sizeof(float) * static_cast<std::size_t>(count);
	if (cached.size() == static_cast<std::size_t>(count) && std::memcmp(cached.data(), value, bytes) == 0)
	{
		return;
	}
	cached.assign(value, value + count);
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniform1fv(location, count, value));
}

void GLframework::Shader::setVector3(std::string_view name, glm::vec3 vec)
{
	const GLint location = uniformLocation(name);
	const auto found = mVectorValues.find(location);
	if (found != mVectorValues.end() && found->second == vec)
	{
		return;
	}
	mVectorValues[location] = vec;
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniform3f(location, vec.x,vec.y,vec.z));
}

void GLframework::Shader::setMat4(std::string_view name, const glm::mat4& values)
{
	const GLint location = uniformLocation(name);
	const auto found = mMatrix4Values.find(location);
	if (found != mMatrix4Values.end() && found->second == values)
	{
		return;
	}
	mMatrix4Values[location] = values;
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniformMatrix4fv(location, 1,GL_FALSE, glm::value_ptr(values)));
}

void GLframework::Shader::setMat3(std::string_view name, const glm::mat3& values)
{
	const GLint location = uniformLocation(name);
	const auto found = mMatrix3Values.find(location);
	if (found != mMatrix3Values.end() && found->second == values)
	{
		return;
	}
	mMatrix3Values[location] = values;
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniformMatrix3fv(location, 1, GL_FALSE, glm::value_ptr(values)));
}


void GLframework::Shader::setVector3(std::string_view name, const float* values)
{
	const GLint location = uniformLocation(name);
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniform3fv(location, 1,values));
}


void GLframework::Shader::setVector3(std::string_view name, float x, float y, float z)
{
	setVector3(name, glm::vec3{ x, y, z });
}


void GLframework::Shader::setInt(std::string_view name, int value)
{
	const GLint location = uniformLocation(name);
	const auto found = mIntValues.find(location);
	if (found != mIntValues.end() && found->second == value)
	{
		return;
	}
	mIntValues[location] = value;
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniform1i(location, value));
}


void GLframework::Shader::setFloat(std::string_view name, float value)
{
	const GLint location = uniformLocation(name);
	const auto found = mFloatValues.find(location);
	if (found != mFloatValues.end() && found->second == value)
	{
		return;
	}
	mFloatValues[location] = value;
	ProfileCounters::addUniformUploads();
	GL_CALL(glUniform1f(location, value));
	//std::cout << value << std::endl;
}


GLuint GLframework::Shader::getProgram() const
{
	return mProgram;
}

GLframework::Shader::Shader(const char* vertexPath, const char* fragmentPath)
{
	std::string vertexCode;
	std::string fragmentCode;

	try
	{
		vertexCode = loadShader(vertexPath);
		fragmentCode = loadShader(fragmentPath);
	}
	catch (std::ifstream::failure& e)
	{
		std::cout << "ERROR: Shader File Error: " << e.what() << std::endl;
	}
	
	const char* vertexShaderSource = vertexCode.c_str();
	const char* fragmentShaderSource = fragmentCode.c_str();

	GLuint vertexShader{ 0 }, fragmentShader{ 0 };
	vertexShader = glCreateShader(GL_VERTEX_SHADER);
	fragmentShader = glCreateShader(GL_FRAGMENT_SHADER);
	

	glShaderSource(vertexShader, 1, &vertexShaderSource, NULL);
	glShaderSource(fragmentShader, 1, &fragmentShaderSource, NULL);

	
	glCompileShader(vertexShader);
	checkShaderErrors(vertexShader, "VERTEX_COMPILE", vertexPath);
	glCompileShader(fragmentShader);
	checkShaderErrors(fragmentShader, "FRAGMENT_COMPILE", fragmentPath);


	//GLuint program{ 0 };
	mProgram = glCreateProgram();
	glAttachShader(mProgram, vertexShader);
	glAttachShader(mProgram, fragmentShader);

	glLinkProgram(mProgram);
	checkShaderErrors(mProgram, "LINK", std::string(vertexPath) + " + " + fragmentPath);

	glDeleteShader(vertexShader);
	glDeleteShader(fragmentShader);
	GL_CALL(glEnable(GL_BLEND));
}

GLframework::Shader::Shader(const char* computePath)
{
	std::string computeCode;

	try
	{
		computeCode = loadShader(computePath);
	}
	catch (std::ifstream::failure& e)
	{
		std::cout << "ERROR: Shader File Error: " << e.what() << std::endl;
	}

	const char* computeShaderSource = computeCode.c_str();
	GLuint computeShader{ 0 };
	computeShader = glCreateShader(GL_COMPUTE_SHADER);
	glShaderSource(computeShader, 1, &computeShaderSource, NULL);
	glCompileShader(computeShader);
	checkShaderErrors(computeShader, "COMPUTE_COMPILE", computePath);

	mProgram = glCreateProgram();
	glAttachShader(mProgram, computeShader);
	glLinkProgram(mProgram);
	checkShaderErrors(mProgram, "LINK", computePath);
	glDeleteShader(computeShader);
}

GLframework::Shader::~Shader()
{
	
}


void GLframework::Shader::begin()
{
	ProfileCounters::addShaderUses();
	GL_CALL(glUseProgram(mProgram));
}

void GLframework::Shader::end()
{
	GL_CALL(glUseProgram(0));
}


void GLframework::Shader::checkShaderErrors(GLuint target, const std::string& type, const std::string& context)
{
	int success{ 0 };
	char infoLog[4096]{};
	if(type == "VERTEX_COMPILE" || type == "FRAGMENT_COMPILE" || type == "COMPUTE_COMPILE")
	{
		glGetShaderiv(target, GL_COMPILE_STATUS, &success);
		if (!success)
		{
			glGetShaderInfoLog(target, 4096, NULL, infoLog);
			std::cout << "Shader Compile Error[" << type << "] in " << context << ": " << infoLog << std::endl;
		}
	}
	else if(type=="LINK")
	{
		glGetProgramiv(target, GL_LINK_STATUS, &success);
		if (!success)
		{
			glGetProgramInfoLog(target, 4096, NULL, infoLog);
			std::cout << "Shader Link Error in " << context << ": " << infoLog << std::endl;
		}
	}
	else
	{
		std::cout << "Error: Check shader errors Type is wrong" << std::endl;
	}
}


