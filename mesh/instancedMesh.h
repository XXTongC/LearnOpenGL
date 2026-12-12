#pragma once
#include "mesh.h"
#include <algorithm>
#include <string>
#include <vector>
namespace GLframework
{
	class InstancedMesh : public Mesh
	{
	public:
		InstancedMesh(std::shared_ptr<Geometry> geometry, std::shared_ptr<Material> material,unsigned int instanceCount,bool matricesUpdateState = true)
			:Mesh(geometry,material),mInstanceCount(instanceCount),mMatricesUpdateState(matricesUpdateState)
		{
			this->setType(GLframework::ObjectType::InstancedMesh);
			mMatrixCapacity = instanceCount;
			mInstanceMatrices.assign(instanceCount, glm::mat4(0.0f));

			glGenBuffers(1, &mMatrixVbo);
			glBindBuffer(GL_ARRAY_BUFFER, mMatrixVbo);
			glBufferData(GL_ARRAY_BUFFER, sizeof(glm::mat4) * instanceCount, mInstanceMatrices.data(), GL_DYNAMIC_DRAW);

			glBindVertexArray(this->getGeometry()->getVao( ));
			glBindBuffer(GL_ARRAY_BUFFER, mMatrixVbo);
			const std::string matrixlocationName[ ]{"col0","col1","col2","col3"};
			for(int i = 0;i<4;i++ )
			{
				GLuint matrixLocation = glGetAttribLocation(this->getGeometry()->getShader()->getProgram( ), matrixlocationName[i].c_str());
				glEnableVertexAttribArray(matrixLocation);
				glVertexAttribPointer(matrixLocation,4, GL_FLOAT,GL_FALSE,sizeof(glm::mat4),(void*)(sizeof(float) * i * 4));
				glVertexAttribDivisor(matrixLocation, 1);	//��һ��ʵ������
			}
			glBindVertexArray(0);
		}
		~InstancedMesh( )
		{
			
		}
		// Uploads a (possibly compacted) matrix list and sets the draw instance
		// count. The buffer keeps its full capacity; the unused tail is rewritten
		// as zero matrices because some drivers step the attribute divisor over
		// the whole allocation, which would otherwise mix in stale or undefined
		// bytes and make the belt capture differ between runs.
		void uploadMatrices(const std::vector<glm::mat4>& matrices)
		{
			const unsigned int count = static_cast<unsigned int>(matrices.size());
			mInstanceCount = count;
			if (count == 0 || mMatrixCapacity == 0)
			{
				return;
			}
			if (mUploadScratch.size() != mMatrixCapacity)
			{
				mUploadScratch.assign(mMatrixCapacity, glm::mat4(0.0f));
			}
			std::fill(mUploadScratch.begin(), mUploadScratch.end(), glm::mat4(0.0f));
			const unsigned int copied = std::min(count, mMatrixCapacity);
			std::copy(matrices.begin(), matrices.begin() + copied, mUploadScratch.begin());
			glBindBuffer(GL_ARRAY_BUFFER, mMatrixVbo);
			glBufferSubData(
				GL_ARRAY_BUFFER,
				0,
				sizeof(glm::mat4) * mMatrixCapacity,
				mUploadScratch.data()
			);
			glBindBuffer(GL_ARRAY_BUFFER, 0);
		}

		void updateMatrices( );
		void setMatrixVbo(unsigned int value );
		void setInstanceCount(unsigned int value);
		void setMatricesUpdateState(int value);
		int getMatricesUpdateState( ) const;
		unsigned int getMatrixVbo( ) const;
		unsigned int getInstanceCount( ) const;
		void sortMatrix(glm::mat4 viewMatrix);
		std::vector<glm::mat4> mInstanceMatrices;
	private:
		unsigned int	mInstanceCount{ 0 };
		unsigned int	mMatrixVbo{ 0 };
		unsigned int	mMatrixCapacity{ 0 };
		std::vector<glm::mat4> mUploadScratch{};
		//1 : uniformway, 0 : attribway
		int				mMatricesUpdateState = 1;
	};
}
