#include "geometry.h"

#include <sstream>

using namespace GLframework;

namespace
{
	glm::vec3 readVec3(const std::vector<float>& values, size_t index)
	{
		const size_t offset = index * 3;
		if (offset + 2 >= values.size())
		{
			return glm::vec3(0.0f);
		}

		return { values[offset], values[offset + 1], values[offset + 2] };
	}

	glm::vec2 readVec2(const std::vector<float>& values, size_t index)
	{
		const size_t offset = index * 2;
		if (offset + 1 >= values.size())
		{
			return glm::vec2(0.0f);
		}

		return { values[offset], values[offset + 1] };
	}

	glm::vec3 fallbackTangentForNormal(glm::vec3 normal)
	{
		if (glm::length(normal) < 0.0001f)
		{
			return { 1.0f, 0.0f, 0.0f };
		}

		normal = glm::normalize(normal);
		const glm::vec3 helperAxis = glm::abs(normal.y) < 0.999f
			? glm::vec3(0.0f, 1.0f, 0.0f)
			: glm::vec3(1.0f, 0.0f, 0.0f);
		return glm::normalize(glm::cross(helperAxis, normal));
	}

	std::vector<float> buildTangents(
		const std::vector<float>& positions,
		const std::vector<float>& normals,
		const std::vector<float>& uvs,
		const std::vector<unsigned int>& indices
	)
	{
		const size_t vertexCount = positions.size() / 3;
		std::vector<float> tangents(vertexCount * 3, 0.0f);

		for (size_t i = 0; i + 2 < indices.size(); i += 3)
		{
			const unsigned int idx0 = indices[i];
			const unsigned int idx1 = indices[i + 1];
			const unsigned int idx2 = indices[i + 2];
			if (idx0 >= vertexCount || idx1 >= vertexCount || idx2 >= vertexCount)
			{
				continue;
			}

			const glm::vec3 pos0 = readVec3(positions, idx0);
			const glm::vec3 pos1 = readVec3(positions, idx1);
			const glm::vec3 pos2 = readVec3(positions, idx2);
			const glm::vec2 uv0 = readVec2(uvs, idx0);
			const glm::vec2 uv1 = readVec2(uvs, idx1);
			const glm::vec2 uv2 = readVec2(uvs, idx2);

			const glm::vec3 edge1 = pos1 - pos0;
			const glm::vec3 edge2 = pos2 - pos0;
			const glm::vec2 deltaUV1 = uv1 - uv0;
			const glm::vec2 deltaUV2 = uv2 - uv0;
			const float determinant = deltaUV1.x * deltaUV2.y - deltaUV2.x * deltaUV1.y;
			if (glm::abs(determinant) < 0.0001f)
			{
				continue;
			}

			const float f = 1.0f / determinant;
			const glm::vec3 tangent = f * (deltaUV2.y * edge1 - deltaUV1.y * edge2);
			for (const unsigned int index : { idx0, idx1, idx2 })
			{
				tangents[index * 3] += tangent.x;
				tangents[index * 3 + 1] += tangent.y;
				tangents[index * 3 + 2] += tangent.z;
			}
		}

		for (size_t i = 0; i < vertexCount; ++i)
		{
			glm::vec3 normal = readVec3(normals, i);
			glm::vec3 tangent = readVec3(tangents, i);
			if (glm::length(tangent) < 0.0001f)
			{
				tangent = fallbackTangentForNormal(normal);
			}
			else
			{
				normal = glm::length(normal) < 0.0001f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::normalize(normal);
				tangent = tangent - normal * glm::dot(normal, tangent);
				tangent = glm::length(tangent) < 0.0001f ? fallbackTangentForNormal(normal) : glm::normalize(tangent);
			}

			tangents[i * 3] = tangent.x;
			tangents[i * 3 + 1] = tangent.y;
			tangents[i * 3 + 2] = tangent.z;
		}

		return tangents;
	}

	void bindFloatAttribute(GLuint& vbo, GLint location, GLint componentCount, const void* data, GLsizeiptr byteSize)
	{
		if (location == -1 || data == nullptr || byteSize <= 0)
		{
			return;
		}

		glGenBuffers(1, &vbo);
		glBindBuffer(GL_ARRAY_BUFFER, vbo);
		glBufferData(GL_ARRAY_BUFFER, byteSize, data, GL_STATIC_DRAW);
		glEnableVertexAttribArray(static_cast<GLuint>(location));
		glVertexAttribPointer(static_cast<GLuint>(location), componentCount, GL_FLOAT, GL_FALSE, componentCount * sizeof(float), (void*)0);
	}

	void bindTangentAttribute(GLuint& tangentVbo, GLint tangentLocation, const std::vector<float>& tangents)
	{
		bindFloatAttribute(tangentVbo, tangentLocation, 3, tangents.data(), static_cast<GLsizeiptr>(tangents.size() * sizeof(float)));
	}
}

std::shared_ptr<Shader> Geometry::getShader()
{
    return mShader;
}

void Geometry::setSourceRecipe(const std::string& value)
{
	mSourceRecipe = value;
}

const std::string& Geometry::getSourceRecipe() const
{
	return mSourceRecipe;
}

void Geometry::initializeBounds(const float* positions, size_t count)
{
	mBoundsReady = true;
	mBoundsMin = glm::vec3(0.0f);
	mBoundsMax = glm::vec3(0.0f);

	const size_t vertexCount = count / 3;
	mHasPositionBounds = vertexCount != 0 && count % 3 == 0;
	if (!mHasPositionBounds)
	{
		return;
	}

	mBoundsMin = glm::vec3(positions[0], positions[1], positions[2]);
	mBoundsMax = mBoundsMin;
	for (size_t i = 0; i < count; ++i)
	{
		if (!std::isfinite(positions[i]))
		{
			mHasPositionBounds = false;
			return;
		}
	}
	for (size_t i = 1; i < vertexCount; ++i)
	{
		const glm::vec3 position(positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]);
		mBoundsMin = glm::min(mBoundsMin, position);
		mBoundsMax = glm::max(mBoundsMax, position);
	}
}

void Geometry::ensureBounds() const
{
	if (mBoundsReady)
	{
		return;
	}

	mBoundsReady = true;
	mBoundsMin = glm::vec3(0.0f);
	mBoundsMax = glm::vec3(0.0f);
	if (mPosVbo == 0)
	{
		return;
	}

	GLint previousBuffer = 0;
	glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &previousBuffer);

	glBindBuffer(GL_ARRAY_BUFFER, mPosVbo);
	GLint byteSize = 0;
	glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &byteSize);
	if (byteSize > 0 && byteSize % static_cast<GLint>(sizeof(float)) == 0)
	{
		std::vector<float> positions(static_cast<size_t>(byteSize) / sizeof(float));
		glGetBufferSubData(GL_ARRAY_BUFFER, 0, byteSize, positions.data());

		const size_t vertexCount = positions.size() / 3;
		if (vertexCount > 0)
		{
			mBoundsMin = glm::vec3(positions[0], positions[1], positions[2]);
			mBoundsMax = mBoundsMin;
			for (size_t i = 1; i < vertexCount; ++i)
			{
				const glm::vec3 position(positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]);
				mBoundsMin = glm::min(mBoundsMin, position);
				mBoundsMax = glm::max(mBoundsMax, position);
			}
		}
	}

	glBindBuffer(GL_ARRAY_BUFFER, static_cast<GLuint>(previousBuffer));
}

glm::vec3 Geometry::getBoundsMin() const
{
	ensureBounds();
	return mBoundsMin;
}

glm::vec3 Geometry::getBoundsMax() const
{
	ensureBounds();
	return mBoundsMax;
}

void Geometry::prepareBounds() const
{
	ensureBounds();
}

Geometry::Geometry(
    std::shared_ptr<GLframework::Shader> shader,
    const std::vector<float>& positions,
    const std::vector<float>& normals,
    const std::vector<float>& uvs,
    const std::vector<unsigned int>& indices,
    const std::vector<float>& tangents
)
{
    mShader = shader;
    mIndicesCount = static_cast<GLsizei>(indices.size());
    mVertexCount = static_cast<GLsizei>(positions.size() / 3);
    initializeBounds(positions);

    GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
    GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
    GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");

    glGenVertexArrays(1, &mVao);
    glBindVertexArray(mVao);

    bindFloatAttribute(mPosVbo, positionLocation, 3, positions.data(), static_cast<GLsizeiptr>(positions.size() * sizeof(float)));
    bindFloatAttribute(mUvVbo, uvLocation, 2, uvs.data(), static_cast<GLsizeiptr>(uvs.size() * sizeof(float)));
    bindFloatAttribute(mNormalVbo, normalLocation, 3, normals.data(), static_cast<GLsizeiptr>(normals.size() * sizeof(float)));

    bindTangentAttribute(mTangentVbo, tangentLocation, tangents);

    glGenBuffers(1, &mEbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mEbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(GLuint), indices.data(), GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mEbo);

    glBindVertexArray(0);

}

Geometry::~Geometry()
{
	if(mVao!=0)
		glDeleteVertexArrays(1, &mVao);
	if(mPosVbo!=0)
		glDeleteBuffers(1, &mPosVbo);
	if(mUvVbo!=0)
		glDeleteBuffers(1, &mUvVbo);
	if(mColorVbo!=0)
		glDeleteBuffers(1, &mColorVbo);
	if(mNormalVbo!=0)
		glDeleteBuffers(1, &mNormalVbo);
	if (mEbo != 0)
		glDeleteBuffers(1, &mEbo);
    if (mTangentVbo != 0)
        glDeleteBuffers(1, &mTangentVbo);
}

void Geometry::setShader(std::shared_ptr<GLframework::Shader>shader)
{
    mShader = shader;
}

namespace
{
	std::string recipeNumber(float value)
	{
		std::ostringstream stream;
		stream << value;
		return stream.str();
	}
}

std::shared_ptr<Geometry> Geometry::createTorus(
	std::shared_ptr<GLframework::Shader> shader,
	float ringRadius,
	float tubeRadius,
	int ringSegments,
	int tubeSegments
)
{
	if (ringSegments < 3) { ringSegments = 3; }
	if (tubeSegments < 3) { tubeSegments = 3; }

	const float twoPi = 2.0f * glm::pi<float>();
	std::vector<float> positions;
	std::vector<float> normals;
	std::vector<float> uvs;
	std::vector<unsigned int> indices;
	const std::size_t vertexCount =
		static_cast<std::size_t>(ringSegments + 1) * static_cast<std::size_t>(tubeSegments + 1);
	positions.reserve(vertexCount * 3);
	normals.reserve(vertexCount * 3);
	uvs.reserve(vertexCount * 2);

	for (int i = 0; i <= ringSegments; ++i)
	{
		const float u = twoPi * static_cast<float>(i) / static_cast<float>(ringSegments);
		const glm::vec3 radial{ std::cos(u), 0.0f, std::sin(u) };
		const glm::vec3 center = radial * ringRadius;
		for (int j = 0; j <= tubeSegments; ++j)
		{
			const float v = twoPi * static_cast<float>(j) / static_cast<float>(tubeSegments);
			const glm::vec3 normal = radial * std::cos(v) + glm::vec3{ 0.0f, std::sin(v), 0.0f };
			const glm::vec3 point = center + normal * tubeRadius;
			positions.insert(positions.end(), { point.x, point.y, point.z });
			normals.insert(normals.end(), { normal.x, normal.y, normal.z });
			uvs.insert(uvs.end(), {
				static_cast<float>(i) / static_cast<float>(ringSegments),
				static_cast<float>(j) / static_cast<float>(tubeSegments)
			});
		}
	}

	const unsigned int stride = static_cast<unsigned int>(tubeSegments + 1);
	for (int i = 0; i < ringSegments; ++i)
	{
		for (int j = 0; j < tubeSegments; ++j)
		{
			const unsigned int a = static_cast<unsigned int>(i) * stride + static_cast<unsigned int>(j);
			const unsigned int b = a + stride;
			const unsigned int c = b + 1u;
			const unsigned int d = a + 1u;
			indices.insert(indices.end(), { a, b, d, b, c, d });
		}
	}

	auto geometry = std::make_shared<Geometry>(shader, positions, normals, uvs, indices);
	geometry->setSourceRecipe("torus(" + recipeNumber(ringRadius) + "," + recipeNumber(tubeRadius) + ";" + std::to_string(ringSegments) + "x" + std::to_string(tubeSegments) + ")");
	return geometry;
}

std::shared_ptr<Geometry> Geometry::createRing(
	std::shared_ptr<GLframework::Shader> shader,
	float innerRadius,
	float outerRadius,
	int segments
)
{
	if (segments < 3)
	{
		segments = 3;
	}
	const float inner = std::max(innerRadius, 0.0f);
	const float outer = std::max(outerRadius, inner + 1e-4f);

	std::vector<float> positions;
	std::vector<float> normals;
	std::vector<float> uvs;
	std::vector<unsigned int> indices;
	positions.reserve(static_cast<std::size_t>(segments + 1) * 6);
	normals.reserve(static_cast<std::size_t>(segments + 1) * 6);
	uvs.reserve(static_cast<std::size_t>(segments + 1) * 4);

	for (int i = 0; i <= segments; ++i)
	{
		const float angle = 2.0f * glm::pi<float>() * static_cast<float>(i) / static_cast<float>(segments);
		const float c = std::cos(angle);
		const float s = std::sin(angle);

		positions.insert(positions.end(), { inner * c, 0.0f, inner * s });
		positions.insert(positions.end(), { outer * c, 0.0f, outer * s });
		normals.insert(normals.end(), { 0.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f });
		uvs.insert(uvs.end(), { 0.0f, 0.5f, 1.0f, 0.5f });
	}

	for (int i = 0; i < segments; ++i)
	{
		const unsigned int inner0 = static_cast<unsigned int>(i * 2);
		const unsigned int outer0 = inner0 + 1;
		const unsigned int inner1 = inner0 + 2;
		const unsigned int outer1 = inner0 + 3;
		// Counter-clockwise seen from +Y.
		indices.insert(indices.end(), { inner0, inner1, outer0 });
		indices.insert(indices.end(), { inner1, outer1, outer0 });
	}

	auto geometry = std::make_shared<Geometry>(shader, positions, normals, uvs, indices);
	geometry->setSourceRecipe("ring(" + recipeNumber(inner) + "," + recipeNumber(outer) + ";seg=" + std::to_string(segments) + ")");
	return geometry;
}

//need checck
std::shared_ptr<Geometry> Geometry::createPlane(std::shared_ptr<GLframework::Shader> shader,float width, float height)
{
	auto geometry = std::make_shared<GLframework::Geometry>(shader);
	geometry->setSourceRecipe("plane(" + recipeNumber(width) + "," + recipeNumber(height) + ")");
    std::vector<float> tangents;
	geometry->mIndicesCount = 6;

    float halfW = width / 2.0f;
    float halfH = height / 2.0f;

    float positions[] = {
        -halfW,-halfH,0.0f,
        halfW,-halfH,0.0f,
        halfW,halfH,0.0f,
        -halfW,halfH,0.0f,
    };

    float uvs[] = {
        0.0f,0.0f,
        1.0f,0.0f,
        1.0f,1.0f,
        0.0f,1.0f,
    };

    float colors[] = {
       
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f,
        0.0f, 1.0f, 0.0f, 1.0f, 
        0.0f, 1.0f, 0.0f, 1.0f, 
    	0.0f, 0.0f, 1.0f, 1.0f,
    	0.0f, 0.0f, 1.0f, 1.0f, 
    };

    float normals[] = {
        0.0f,0.0f,1.0f,
        0.0f,0.0f,1.0f,
        0.0f,0.0f,1.0f,
        0.0f,0.0f,1.0f,
    };

    GLuint ebos[] = {
        0,1,2,
        2,3,0,
    };

    //  tangent
    tangents.resize(12);
    for (int i = 0; i < 6; i += 3)
    {
        //  1 get vertices of current triangle
        int idx0 = ebos[i];
        int idx1 = ebos[i + 1];
        int idx2 = ebos[i + 2];

        //  2 find vertices information from vertices array by reference of three vertices
        auto p0 = glm::vec3(positions[idx0 * 3], positions[idx0 * 3 + 1], positions[idx0 * 3 + 2]);
        auto p1 = glm::vec3(positions[idx1 * 3], positions[idx1 * 3 + 1], positions[idx1 * 3 + 2]);
        auto p2 = glm::vec3(positions[idx2 * 3], positions[idx2 * 3 + 1], positions[idx2 * 3 + 2]);

        //  3 find uv information from uv array by reference of three vertices
        auto uv0 = glm::vec2(uvs[idx0 * 2], uvs[idx0 * 2 + 1]);
        auto uv1 = glm::vec2(uvs[idx1 * 2], uvs[idx1 * 2 + 1]);
        auto uv2 = glm::vec2(uvs[idx2 * 2], uvs[idx2 * 2 + 1]);

        //  4 calculate the tangent of the current triangle according to the formula

        glm::vec3 e0 = p1 - p0;
        glm::vec3 e1 = p2 - p1;

        glm::vec2 dUV0 = uv1 - uv0;
        glm::vec2 dUV1 = uv2 - uv1;

        float f = 1.0f / (dUV0.x * dUV1.y - dUV1.x * dUV0.y);
        glm::vec3 tangent;
        tangent.x = f * (dUV1.y * e0.x - dUV0.y * e1.x);
        tangent.y = f * (dUV1.y * e0.y - dUV0.y * e1.y);
        tangent.z = f * (dUV0.y * e0.z - dUV0.y * e1.z);
        tangent = glm::normalize(tangent);
        //  5 for the normal of the three vertices of this triangle, tangent is orthogonalized
        auto n0 = glm::normalize(glm::vec3(normals[idx0 * 3], normals[idx0 * 3 + 1], normals[idx0 * 3 + 2]));
        auto n1 = glm::normalize(glm::vec3(normals[idx1 * 3], normals[idx1 * 3 + 1], normals[idx1 * 3 + 2]));
        auto n2 = glm::normalize(glm::vec3(normals[idx2 * 3], normals[idx2 * 3 + 1], normals[idx2 * 3 + 2]));

        auto t0 = tangent - glm::dot(tangent, n0) * n0;
        auto t1 = tangent - glm::dot(tangent, n1) * n1;
        auto t2 = tangent - glm::dot(tangent, n2) * n2;


        //  6 add to each tangent
        tangents[idx0 * 3] += t0.x;
        tangents[idx0 * 3 + 1] += t0.y;
        tangents[idx0 * 3 + 2] += t0.z;

        tangents[idx1 * 3] += t1.x;
        tangents[idx1 * 3 + 1] += t1.y;
        tangents[idx1 * 3 + 2] += t1.z;

        tangents[idx2 * 3] += t2.x;
        tangents[idx2 * 3 + 1] += t2.y;
        tangents[idx2 * 3 + 2] += t2.z;

    }

    //  6 normalize the final tangent for each vertex
    for (int i = 0; i < tangents.size(); i += 3)
    {
        glm::vec3 tangent = glm::normalize(glm::vec3(tangents[i], tangents[i + 1], tangents[i + 2]));
        tangents[i] = tangent.x;
        tangents[i + 1] = tangent.y;
        tangents[i + 2] = tangent.z;
    }

    GLuint& ebo = geometry->mEbo,& vao =geometry->mVao,& colorVbo = geometry->mColorVbo,& uvVbo = geometry->mUvVbo,& posVbo = geometry->mPosVbo,& normalVbo = geometry->mNormalVbo,&tangentVbo = geometry->mTangentVbo;

	GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
    GLint colorLocation = glGetAttribLocation(shader->getProgram(), "aColor");
    GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
    GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);

    geometry->initializeBounds(positions, sizeof(positions) / sizeof(float));
    bindFloatAttribute(posVbo, positionLocation, 3, positions, sizeof(positions));
    bindFloatAttribute(uvVbo, uvLocation, 2, uvs, sizeof(uvs));

    bindFloatAttribute(colorVbo, colorLocation, 4, colors, sizeof(colors));

    bindFloatAttribute(normalVbo, normalLocation, 3, normals, sizeof(normals));

    bindTangentAttribute(tangentVbo, tangentLocation, tangents);

    glGenBuffers(1, &ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ebos), ebos, GL_STATIC_DRAW);

    glBindVertexArray(0);

    return geometry;

}


std::shared_ptr<Geometry> Geometry::createBox(std::shared_ptr<GLframework::Shader> shader,float length, float width, float height)
{
    auto geometry = std::make_shared<GLframework::Geometry>(shader);
	geometry->setSourceRecipe("box(" + recipeNumber(length) + "," + recipeNumber(width) + "," + recipeNumber(height) + ")");
    geometry->mIndicesCount = 36;
    std::vector<float> tangents;
	float position[]
	{
        // Front face (z = height/2)
       -length / 2, -width / 2,  height / 2,  // �ײ���
        length / 2, -width / 2,  height / 2,  // �ײ���
        length / 2,  width / 2,  height / 2,  // ������
       -length / 2,  width / 2,  height / 2,  // ������

       // Back face (z = -height/2)
		-length / 2, -width / 2, -height / 2,  // �ײ���
		-length / 2,  width / 2, -height / 2,  // �ײ���
		length / 2,   width / 2, -height / 2,  // ������
		length / 2,  -width / 2, -height / 2,  // ������

        // Top face (y = width/2)
        -length / 2,  width / 2,  height / 2,  // ����
         length / 2,  width / 2,  height / 2,  // ����
         length / 2,  width / 2, -height / 2,  // ǰ��
        -length / 2,  width / 2, -height / 2,  // ǰ��

        // Bottom face (y = -width/2)
        -length / 2, -width / 2, -height / 2,  // ����
         length / 2, -width / 2, -height / 2,  // ����
         length / 2, -width / 2,  height / 2,  // ǰ��
        -length / 2, -width / 2,  height / 2,  // ǰ��

		// Left face (x = length/2)
        length / 2, -width / 2,  height / 2,  // �ײ���
        length / 2, -width / 2, -height / 2,  // �ײ�ǰ
        length / 2,  width / 2, -height / 2,  // ����ǰ
        length / 2,  width / 2,  height / 2,  // ������

		// Right face (x = -length/2)
		-length / 2, -width / 2, -height / 2,  // �ײ���
		-length / 2, -width / 2,  height / 2,  // �ײ�ǰ
		-length / 2,  width / 2,  height / 2,  // ����ǰ
		-length / 2,  width / 2, -height / 2,  // ������


	};
    float uvs[]
    {
        // Front face
        0.0f, 0.0f, // 0
        1.0f, 0.0f, // 1
        1.0f, 1.0f, // 2
        0.0f, 1.0f, // 3

        // Back face
        0.0f, 0.0f, // 4
        1.0f, 0.0f, // 5
        1.0f, 1.0f, // 6
        0.0f, 1.0f, // 7

        // Top face
        0.0f, 0.0f, // 8
        1.0f, 0.0f, // 9
        1.0f, 1.0f, // 10
        0.0f, 1.0f, // 11

        // Bottom face
        0.0f, 0.0f, // 12
        1.0f, 0.0f, // 13
        1.0f, 1.0f, // 14
        0.0f, 1.0f, // 15

        // Left face
        0.0f, 0.0f, // 16
        1.0f, 0.0f, // 17
        1.0f, 1.0f, // 18
        0.0f, 1.0f, // 19

        // Right face
        0.0f, 0.0f, // 20
        1.0f, 0.0f, // 21
        1.0f, 1.0f, // 22
        0.0f, 1.0f  // 23
    };
    float colors[]{
        // Front face (red)
        1.0f, 0.0f, 0.0f, 1.0f, // 0
        1.0f, 0.0f, 0.0f, 1.0f, // 1
        1.0f, 0.0f, 0.0f, 1.0f, // 2
        1.0f, 0.0f, 0.0f, 1.0f, // 3

        // Back face (green)
        0.0f, 1.0f, 0.0f, 1.0f, // 4
        0.0f, 1.0f, 0.0f, 1.0f, // 5
        0.0f, 1.0f, 0.0f, 1.0f, // 6
        0.0f, 1.0f, 0.0f, 1.0f, // 7

        // Top face (blue)
        0.0f, 0.0f, 1.0f, 1.0f, // 8
        0.0f, 0.0f, 1.0f, 1.0f, // 9
        0.0f, 0.0f, 1.0f, 1.0f, // 10
        0.0f, 0.0f, 1.0f, 1.0f, // 11

        // Bottom face (yellow)
        1.0f, 1.0f, 0.0f, 1.0f, // 12
        1.0f, 1.0f, 0.0f, 1.0f, // 13
        1.0f, 1.0f, 0.0f, 1.0f, // 14
        1.0f, 1.0f, 0.0f, 1.0f, // 15

        // Left face (cyan)
        0.0f, 1.0f, 1.0f, 1.0f, // 16
        0.0f, 1.0f, 1.0f, 1.0f, // 17
        0.0f, 1.0f, 1.0f, 1.0f, // 18
        0.0f, 1.0f, 1.0f, 1.0f, // 19

        // Right face (magenta)
        1.0f, 0.0f, 1.0f, 1.0f, // 20
        1.0f, 0.0f, 1.0f, 1.0f, // 21
        1.0f, 0.0f, 1.0f, 1.0f, // 22
        1.0f, 0.0f, 1.0f, 1.0f  // 23
    };
    //��������
    float normals[] = {
        // 前
        0.0f,0.0f,1.0f,
        0.0f,0.0f,1.0f,
        0.0f,0.0f,1.0f,
        0.0f,0.0f,1.0f,
        // 后
        0.0f,0.0f,-1.0f,
        0.0f,0.0f,-1.0f,
        0.0f,0.0f,-1.0f,
        0.0f,0.0f,-1.0f,
        // 上
        0.0f,1.0f,0.0f,
        0.0f,1.0f,0.0f,
        0.0f,1.0f,0.0f,
        0.0f,1.0f,0.0f, 
        // 下
        0.0f,-1.0f,0.0f,
        0.0f,-1.0f,0.0f,
        0.0f,-1.0f,0.0f,
        0.0f,-1.0f,0.0f,
        // 左
        1.0f,0.0f,0.0f,
        1.0f,0.0f,0.0f,
        1.0f,0.0f,0.0f,
        1.0f,0.0f,0.0f,
        // 右
        -1.0f,0.0f,0.0f,
        -1.0f,0.0f,0.0f,
        -1.0f,0.0f,0.0f,
        -1.0f,0.0f,0.0f,

    };

    GLuint ebos[]
	{
    	// Front face
		0, 1, 2, 2, 3, 0,
		// Back face
		4, 5, 6, 6, 7, 4,
		// Top face
		8, 9, 10, 10, 11, 8,
		// Bottom face
		12, 13, 14, 14, 15, 12,
		// Left face
		16, 17, 18, 18, 19, 16,
		// Right face
		20, 21, 22, 22, 23, 20
    };

    //  tangent
    tangents.resize(72);
    for (int i = 0; i < 36; i += 3)
    {
        //  1 get vertices of current triangle
        int idx0 = ebos[i];
        int idx1 = ebos[i + 1];
        int idx2 = ebos[i + 2];

        //  2 find vertices information from vertices array by reference of three vertices
        auto p0 = glm::vec3(position[idx0 * 3], position[idx0 * 3 + 1], position[idx0 * 3 + 2]);
        auto p1 = glm::vec3(position[idx1 * 3], position[idx1 * 3 + 1], position[idx1 * 3 + 2]);
        auto p2 = glm::vec3(position[idx2 * 3], position[idx2 * 3 + 1], position[idx2 * 3 + 2]);

        //  3 find uv information from uv array by reference of three vertices
        auto uv0 = glm::vec2(uvs[idx0 * 2], uvs[idx0 * 2 + 1]);
        auto uv1 = glm::vec2(uvs[idx1 * 2], uvs[idx1 * 2 + 1]);
        auto uv2 = glm::vec2(uvs[idx2 * 2], uvs[idx2 * 2 + 1]);

        //  4 calculate the tangent of the current triangle according to the formula

        glm::vec3 e0 = p1 - p0;
        glm::vec3 e1 = p2 - p1;

        glm::vec2 dUV0 = uv1 - uv0;
        glm::vec2 dUV1 = uv2 - uv1;

        float f = 1.0f / (dUV0.x * dUV1.y - dUV1.x * dUV0.y);
        glm::vec3 tangent;
        tangent.x = f * (dUV1.y * e0.x - dUV0.y * e1.x);
        tangent.y = f * (dUV1.y * e0.y - dUV0.y * e1.y);
        tangent.z = f * (dUV0.y * e0.z - dUV0.y * e1.z);
        tangent = glm::normalize(tangent);
        //  5 for the normal of the three vertices of this triangle, tangent is orthogonalized
        auto n0 = glm::normalize(glm::vec3(normals[idx0 * 3], normals[idx0 * 3 + 1], normals[idx0 * 3 + 2]));
        auto n1 = glm::normalize(glm::vec3(normals[idx1 * 3], normals[idx1 * 3 + 1], normals[idx1 * 3 + 2]));
        auto n2 = glm::normalize(glm::vec3(normals[idx2 * 3], normals[idx2 * 3 + 1], normals[idx2 * 3 + 2]));

        auto t0 = tangent - glm::dot(tangent, n0) * n0;
        auto t1 = tangent - glm::dot(tangent, n1) * n1;
        auto t2 = tangent - glm::dot(tangent, n2) * n2;


        //  6 add to each tangent
        tangents[idx0 * 3] += t0.x;
        tangents[idx0 * 3 + 1] += t0.y;
        tangents[idx0 * 3 + 2] += t0.z;

        tangents[idx1 * 3] += t1.x;
        tangents[idx1 * 3 + 1] += t1.y;
        tangents[idx1 * 3 + 2] += t1.z;

        tangents[idx2 * 3] += t2.x;
        tangents[idx2 * 3 + 1] += t2.y;
        tangents[idx2 * 3 + 2] += t2.z;

    }

    //  6 normalize the final tangent for each vertex
    for (int i = 0; i < tangents.size(); i += 3)
    {
        glm::vec3 tangent = glm::normalize(glm::vec3(tangents[i], tangents[i + 1], tangents[i + 2]));
        tangents[i] = tangent.x;
        tangents[i + 1] = tangent.y;
        tangents[i + 2] = tangent.z;
    }

    GLuint& vao = geometry->mVao,&posVbo = geometry->mPosVbo,&uvVbo = geometry->mUvVbo,&colorVbo = geometry->mColorVbo,&ebo = geometry->mEbo,&normalvbo = geometry->mNormalVbo,&tangentVbo = geometry->mTangentVbo;
    GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
    GLint colorLocation = glGetAttribLocation(shader->getProgram(), "aColor");
    GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
    GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");

	glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);

	geometry->initializeBounds(position, sizeof(position) / sizeof(float));
    bindFloatAttribute(posVbo, positionLocation, 3, position, sizeof(position));
    bindFloatAttribute(uvVbo, uvLocation, 2, uvs, sizeof(uvs));

    bindFloatAttribute(colorVbo, colorLocation, 4, colors, sizeof(colors));

    bindFloatAttribute(normalvbo, normalLocation, 3, normals, sizeof(normals));
    bindTangentAttribute(tangentVbo, tangentLocation, tangents);

    glGenBuffers(1, &ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(ebos), ebos, GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, geometry->mEbo);

    glBindVertexArray(0);
    
	return geometry;
}

namespace
{
	// Deterministic lumpiness for the asteroid boulders: three incommensurate
	// sine waves keyed by the seed, so (seed, direction) always maps to the
	// same displacement and every rock variant is reproducible across runs.
	float asteroidLumpiness(const glm::vec3& direction, unsigned int seed)
	{
		const float offset = static_cast<float>(seed & 0xffffu) * 0.0173f;
		const float a = std::sin(glm::dot(direction, glm::vec3(2.7f, 1.3f, 4.1f)) + offset);
		const float b = std::sin(glm::dot(direction, glm::vec3(-3.1f, 5.2f, 1.7f)) * 2.3f + offset * 1.7f);
		const float c = std::sin(glm::dot(direction, glm::vec3(4.3f, -2.2f, 3.3f)) * 4.1f + offset * 2.9f);
		return 0.55f * a + 0.30f * b + 0.15f * c;
	}
}

std::shared_ptr<Geometry> Geometry::createIrregularSphere(
	std::shared_ptr<GLframework::Shader> shader,
	float radius,
	int latitude,
	int longitude,
	unsigned int seed,
	float lumpiness
)
{
	const int lat = std::max(latitude, 3);
	const int lon = std::max(longitude, 4);
	auto geometry = std::make_shared<GLframework::Geometry>(shader);
	geometry->setSourceRecipe("irregularSphere(" + recipeNumber(radius) + ";" + std::to_string(lat) + "x" + std::to_string(lon) + ";seed=" + std::to_string(seed) + ";lump=" + recipeNumber(lumpiness) + ")");

	std::vector<float> vertices;
	std::vector<float> uvs;
	std::vector<float> colors;
	std::vector<float> normals;
	std::vector<unsigned int> indices;

	for (int i = 0; i <= lat; ++i)
	{
		const float phi = glm::pi<float>() * static_cast<float>(i) / static_cast<float>(lat);
		for (int j = 0; j <= lon; ++j)
		{
			const float theta = 2.0f * glm::pi<float>() * static_cast<float>(j) / static_cast<float>(lon);
			const glm::vec3 direction = glm::normalize(glm::vec3(
				std::sin(phi) * std::cos(theta),
				std::cos(phi),
				std::sin(phi) * std::sin(theta)
			));
			// Domain-warp the direction a little before sampling so the lumps
			// are not symmetric around the poles.
			const glm::vec3 warped = glm::normalize(direction + 0.35f * asteroidLumpiness(direction * 1.7f, seed + 11u) * direction);
			const float displaced = radius * (1.0f + lumpiness * asteroidLumpiness(warped, seed));
			const glm::vec3 position = direction * displaced;

			vertices.push_back(position.x);
			vertices.push_back(position.y);
			vertices.push_back(position.z);

			uvs.push_back(1.0f - static_cast<float>(j) / static_cast<float>(lon));
			uvs.push_back(1.0f - static_cast<float>(i) / static_cast<float>(lat));

			colors.push_back(direction.x * 0.5f + 0.5f);
			colors.push_back(direction.y * 0.5f + 0.5f);
			colors.push_back(direction.z * 0.5f + 0.5f);
			colors.push_back(1.0f);

			// Radial normals keep the rubble smooth-shaded; at belt distances
			// the lumps read through the silhouette anyway.
			normals.push_back(direction.x);
			normals.push_back(direction.y);
			normals.push_back(direction.z);
		}
	}

	for (int i = 0; i < lat; ++i)
	{
		for (int j = 0; j < lon; ++j)
		{
			const unsigned int p1 = static_cast<unsigned int>(i * (lon + 1) + j);
			const unsigned int p2 = p1 + static_cast<unsigned int>(lon + 1);
			const unsigned int p3 = p1 + 1u;
			const unsigned int p4 = p2 + 1u;
			indices.push_back(p1);
			indices.push_back(p2);
			indices.push_back(p3);
			indices.push_back(p3);
			indices.push_back(p2);
			indices.push_back(p4);
		}
	}

	const std::vector<float> tangents = buildTangents(vertices, normals, uvs, indices);

	GLuint& vao = geometry->mVao;
	GLuint& posVbo = geometry->mPosVbo;
	GLuint& uvVbo = geometry->mUvVbo;
	GLuint& colorVbo = geometry->mColorVbo;
	GLuint& normalVbo = geometry->mNormalVbo;
	GLuint& tangentVbo = geometry->mTangentVbo;
	GLuint& ebo = geometry->mEbo;

	const GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
	const GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
	const GLint colorLocation = glGetAttribLocation(shader->getProgram(), "aColor");
	const GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
	const GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");

	glGenVertexArrays(1, &vao);
	glBindVertexArray(vao);
	bindFloatAttribute(posVbo, positionLocation, 3, vertices.data(), static_cast<GLsizeiptr>(vertices.size() * sizeof(float)));
	bindFloatAttribute(uvVbo, uvLocation, 2, uvs.data(), static_cast<GLsizeiptr>(uvs.size() * sizeof(float)));
	bindFloatAttribute(colorVbo, colorLocation, 4, colors.data(), static_cast<GLsizeiptr>(colors.size() * sizeof(float)));
	bindFloatAttribute(normalVbo, normalLocation, 3, normals.data(), static_cast<GLsizeiptr>(normals.size() * sizeof(float)));
	bindTangentAttribute(tangentVbo, tangentLocation, tangents);

	glGenBuffers(1, &ebo);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * sizeof(unsigned int)), indices.data(), GL_STATIC_DRAW);
	geometry->mIndicesCount = static_cast<GLsizei>(indices.size());
	geometry->initializeBounds(vertices);
	glBindVertexArray(0);
	return geometry;
}

std::shared_ptr<Geometry> Geometry::createSphere(std::shared_ptr< GLframework::Shader> shader,float radius, int mLatitude, int mLong)
{
	auto geometry = std::make_shared<GLframework::Geometry>(shader);
	geometry->setSourceRecipe("sphere(" + recipeNumber(radius) + ";" + std::to_string(mLatitude) + "x" + std::to_string(mLong) + ")");
    std::vector<float>vertices;
    std::vector<float>uvs;
    std::vector<float>colors;
    std::vector<float> normals;
    std::vector<float> tangents;
    std::vector<int>ebos;
    //  position,uvs,colors
    for(int i = 0;i<=mLatitude;i++)
    {
	    for(int j = 0;j<=mLong;j++)
	    {
            float phi = glm::pi<float>() * static_cast<float>(i)/ static_cast<float>(mLatitude);
            float theta = 2 * glm::pi<float>() * static_cast<float>(j) / static_cast<float>(mLong);

            float x = radius * std::sin(phi) * std::cos(theta);
            float z = radius * std::sin(phi) * std::sin(theta);
            float y = radius * cos(phi);

            float v = 1.0f - static_cast<float>(i) / static_cast<float>(mLatitude);
            float u = 1.0f - static_cast<float>(j) / static_cast<float>(mLong);

            vertices.push_back(x);
            vertices.push_back(y);
            vertices.push_back(z);

            uvs.push_back(u);
            uvs.push_back(v);

            colors.push_back((x+1)/2);
            colors.push_back((y+1)/2);
            colors.push_back((z+1)/2);
            colors.push_back(1.0f);

            normals.push_back(x);
            normals.push_back(y);
            normals.push_back(z);

	    }
    }
    //  ebo
    for(int i = 0;i<mLatitude;i++)
    {
	    for(int j = 0;j<mLong;j++)
	    {
            int p1 = i * (mLong + 1) + j;
            int p2 = p1 + (mLong + 1);
            int p3 = p1 + 1;
            int p4 = p2 + 1;

            ebos.push_back(p1);
            ebos.push_back(p2);
            ebos.push_back(p3);

            ebos.push_back(p3);
            ebos.push_back(p2);
            ebos.push_back(p4);

	    }
    }

    //  tangent
    tangents.resize(vertices.size());
    for(int i = 0;i<ebos.size();i+=3)
    {
	    //  1 get vertices of current triangle
        int idx0 = ebos[i];
        int idx1 = ebos[i+1];
        int idx2 = ebos[i+2];

        //  2 find vertices information from vertices array by reference of three vertices
        auto p0 = glm::vec3(vertices[idx0 * 3], vertices[idx0 * 3 + 1], vertices[idx0 * 3 + 2]);
        auto p1 = glm::vec3(vertices[idx1 * 3], vertices[idx1 * 3 + 1], vertices[idx1 * 3 + 2]);
        auto p2 = glm::vec3(vertices[idx2 * 3], vertices[idx2 * 3 + 1], vertices[idx2 * 3 + 2]);

    	//  3 find uv information from uv array by reference of three vertices
        auto uv0 = glm::vec2(uvs[idx0 * 2], uvs[idx0 * 2 + 1]);
        auto uv1 = glm::vec2(uvs[idx1 * 2], uvs[idx1 * 2 + 1]);
        auto uv2 = glm::vec2(uvs[idx2 * 2], uvs[idx2 * 2 + 1]);

        //  4 calculate the tangent of the current triangle according to the formula

        glm::vec3 e0 = p1 - p0;
        glm::vec3 e1 = p2 - p1;

        glm::vec2 dUV0 = uv1 - uv0;
        glm::vec2 dUV1 = uv2 - uv1;

        float f = 1.0f / (dUV0.x * dUV1.y - dUV1.x * dUV0.y);
        glm::vec3 tangent;
        tangent.x = f * (dUV1.y * e0.x - dUV0.y * e1.x);
        tangent.y = f * (dUV1.y * e0.y - dUV0.y * e1.y);
        tangent.z = f * (dUV0.y * e0.z - dUV0.y * e1.z);
        tangent = glm::normalize(tangent);
        //  5 for the normal of the three vertices of this triangle, tangent is orthogonalized
        auto n0 = glm::normalize(glm::vec3(normals[idx0 * 3], normals[idx0 * 3 + 1], normals[idx0 * 3 + 2]));
        auto n1 = glm::normalize(glm::vec3(normals[idx1 * 3], normals[idx1 * 3 + 1], normals[idx1 * 3 + 2]));
        auto n2 = glm::normalize(glm::vec3(normals[idx2 * 3], normals[idx2 * 3 + 1], normals[idx2 * 3 + 2]));

        auto t0 = tangent - glm::dot(tangent, n0) * n0;
        auto t1 = tangent - glm::dot(tangent, n1) * n1;
        auto t2 = tangent - glm::dot(tangent, n2) * n2;


        //  6 add to each tangent
        tangents[idx0 * 3] += t0.x;
        tangents[idx0 * 3+1] += t0.y;
        tangents[idx0 * 3+2] += t0.z;

        tangents[idx1 * 3] += t1.x;
        tangents[idx1 * 3 + 1] += t1.y;
        tangents[idx1 * 3 + 2] += t1.z;

        tangents[idx2 * 3] += t2.x;
        tangents[idx2 * 3 + 1] += t2.y;
        tangents[idx2 * 3 + 2] += t2.z;

    }

    //  6 normalize the final tangent for each vertex
    for(int i = 0;i<tangents.size();i+=3)
    {
        glm::vec3 tangent = glm::normalize(glm::vec3(tangents[i], tangents[i + 1], tangents[i + 2]));
        tangents[i] = tangent.x;
        tangents[i+1] = tangent.y;
        tangents[i + 2] = tangent.z;
    }


    GLuint& vao = geometry->mVao, &posVbo = geometry->mPosVbo, &uvVbo = geometry->mUvVbo, &colorVob = geometry->mColorVbo, &ebo = geometry->mEbo,&normalVbo = geometry->mNormalVbo,&tangentVbo = geometry->mTangentVbo;
    GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
    GLint colorLocation = glGetAttribLocation(shader->getProgram(), "aColor");
    GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
    GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");

	glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);

    geometry->initializeBounds(vertices);
    bindFloatAttribute(posVbo, positionLocation, 3, vertices.data(), static_cast<GLsizeiptr>(vertices.size() * sizeof(float)));
    bindFloatAttribute(uvVbo, uvLocation, 2, uvs.data(), static_cast<GLsizeiptr>(uvs.size() * sizeof(float)));

    bindFloatAttribute(colorVob, colorLocation, 4, colors.data(), static_cast<GLsizeiptr>(colors.size() * sizeof(float)));

    bindFloatAttribute(normalVbo, normalLocation, 3, normals.data(), static_cast<GLsizeiptr>(normals.size() * sizeof(float)));

    bindTangentAttribute(tangentVbo, tangentLocation, tangents);

    glGenBuffers(1, &ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, ebos.size() * sizeof(int), ebos.data(), GL_STATIC_DRAW);

    geometry->mIndicesCount = static_cast<GLsizei>(ebos.size());
    glBindVertexArray(0);
	return geometry;
}


Geometry::Geometry(
    std::shared_ptr<GLframework::Shader> shader,
    const std::vector<float>& positions,
    const std::vector<float>& normals,
    const std::vector<float>& uvs,
    const std::vector<unsigned int>& indices
)
{
    mShader = shader;
    mIndicesCount = static_cast<GLsizei>(indices.size());
    mVertexCount = static_cast<GLsizei>(positions.size() / 3);
    initializeBounds(positions);
   
    GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
    GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
    GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");


    glGenVertexArrays(1, &mVao);
    glBindVertexArray(mVao);

    bindFloatAttribute(mPosVbo, positionLocation, 3, positions.data(), static_cast<GLsizeiptr>(positions.size() * sizeof(float)));
    bindFloatAttribute(mUvVbo, uvLocation, 2, uvs.data(), static_cast<GLsizeiptr>(uvs.size() * sizeof(float)));
    bindFloatAttribute(mNormalVbo, normalLocation, 3, normals.data(), static_cast<GLsizeiptr>(normals.size() * sizeof(float)));

    const std::vector<float> tangents = buildTangents(positions, normals, uvs, indices);
    bindTangentAttribute(mTangentVbo, tangentLocation, tangents);

    glGenBuffers(1, &mEbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mEbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size()*sizeof(GLuint), indices.data(), GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mEbo);

    glBindVertexArray(0);
}


std::shared_ptr<Geometry> Geometry::createScreenPlane(std::shared_ptr<GLframework::Shader> shader)
{
    std::shared_ptr<Geometry> geometry = std::make_shared<Geometry>(shader);
	geometry->setSourceRecipe("screenPlane()");
    geometry->mIndicesCount = 6;

    // ����positions uv
    float positions[] = {
        -1.0f,   1.0f,
        -1.0f,  -1.0f,
         1.0f,  -1.0f,
         1.0f,   1.0f,
    };

    float uvs[] = {
        0.0f,1.0f,
    	0.0f,0.0f,
        1.0f,0.0f,
        1.0f,1.0f,
    };

    unsigned int indices[] = {
        0,1,2,
        0,2,3,
    };
    // ����vao vbo��
    GLuint& posVbo = geometry->mPosVbo, & uvVbo = geometry->mUvVbo,&ebo = geometry->mEbo,&vao = geometry->mVao;
    GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");

    glGenVertexArrays(1, &geometry->mVao);
    glBindVertexArray(vao);

	bindFloatAttribute(posVbo, positionLocation, 2, positions, sizeof(positions));
    bindFloatAttribute(uvVbo, uvLocation, 2, uvs, sizeof(uvs));


    glGenBuffers(1, &ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, geometry->getIndicesCount() * sizeof(int), indices, GL_STATIC_DRAW);

    return geometry;
}

Geometry::Geometry(
    std::shared_ptr<GLframework::Shader> shader,
    const std::vector<float>& positions,
    const std::vector<float>& normals,
    const std::vector<float>& uvs,
    const std::vector<float>& colors,
    const std::vector<unsigned int>& indices
)
{
    mShader = shader;
    mIndicesCount = static_cast<GLsizei>(indices.size());
    mVertexCount = static_cast<GLsizei>(positions.size() / 3);
    initializeBounds(positions);

    GLint positionLocation = glGetAttribLocation(shader->getProgram(), "aPos");
    GLint uvLocation = glGetAttribLocation(shader->getProgram(), "aUV");
    GLint normalLocation = glGetAttribLocation(shader->getProgram(), "aNormal");
    GLint colorLocation = glGetAttribLocation(shader->getProgram(), "aColor");
    GLint tangentLocation = glGetAttribLocation(shader->getProgram(), "aTangent");

    glGenVertexArrays(1, &mVao);
    glBindVertexArray(mVao);

    bindFloatAttribute(mColorVbo, colorLocation, 3, colors.data(), static_cast<GLsizeiptr>(colors.size() * sizeof(float)));

    bindFloatAttribute(mPosVbo, positionLocation, 3, positions.data(), static_cast<GLsizeiptr>(positions.size() * sizeof(float)));
    bindFloatAttribute(mUvVbo, uvLocation, 2, uvs.data(), static_cast<GLsizeiptr>(uvs.size() * sizeof(float)));
    bindFloatAttribute(mNormalVbo, normalLocation, 3, normals.data(), static_cast<GLsizeiptr>(normals.size() * sizeof(float)));

    const std::vector<float> tangents = buildTangents(positions, normals, uvs, indices);
    bindTangentAttribute(mTangentVbo, tangentLocation, tangents);

    glGenBuffers(1, &mEbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mEbo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, indices.size() * sizeof(GLuint), indices.data(), GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mEbo);

    glBindVertexArray(0);
}
