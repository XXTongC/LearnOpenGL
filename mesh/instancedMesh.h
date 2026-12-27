#pragma once
#include "mesh.h"
#include "../renderer/scene/InstanceUploadProbe.h"
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>
namespace GLframework
{
	// FIX-1 (03-plan FIX-1): the instanced mesh keeps two views of its data:
	//
	//  - the stable view: one entry per *host* instance, indexed by the stable
	//    instance index that the archive/animation authored. Index never moves
	//    when the visible set is compacted; picking and selection use it.
	//  - the visible view: an ordered list of stable indices that is actually
	//    uploaded/drawn. The solar belt compacts the frustum-visible subset, so
	//    the uploaded slot index != stable index.
	//
	// The VBO owns its buffers (deleted in the destructor), rejects uploads over
	// capacity instead of silently clamping, and exposes a revision/epoch pair so
	// shadow caches and the picker can detect real changes:
	//  - instanceRevision bumps whenever the stable matrix content changes;
	//  - instanceSetEpoch bumps only when the whole instance set is rebuilt.
	class InstancedMesh : public Mesh
	{
	public:
		static constexpr unsigned int kMaxInstances = 65536;

		InstancedMesh(std::shared_ptr<Geometry> geometry, std::shared_ptr<Material> material,unsigned int instanceCount,bool matricesUpdateState = true)
			:Mesh(geometry,material),mInstanceCount(instanceCount),mMatricesUpdateState(matricesUpdateState)
		{
			this->setType(GLframework::ObjectType::InstancedMesh);
			mMatrixCapacity = instanceCount;
			mInstanceMatrices.assign(instanceCount, glm::mat4(0.0f));
			mVisibleInstanceIndices.resize(instanceCount);
			for (unsigned int index = 0; index < instanceCount; ++index)
			{
				mVisibleInstanceIndices[index] = index;
			}
			mVisibleMatrices.assign(instanceCount, glm::mat4(0.0f));

			glGenBuffers(1, &mMatrixVbo);
			glBindBuffer(GL_ARRAY_BUFFER, mMatrixVbo);
			glBufferData(GL_ARRAY_BUFFER, sizeof(glm::mat4) * instanceCount, mVisibleMatrices.data(), GL_DYNAMIC_DRAW);
			// The constructor zero-fills every slot, so the tail-clear upload
			// below starts from a known-zero VBO and an empty uploaded prefix.
			mLastUploadedVbo = mMatrixVbo;
			mUploadedVisibleCount = 0;

			glBindVertexArray(this->getGeometry()->getVao( ));
			glBindBuffer(GL_ARRAY_BUFFER, mMatrixVbo);
			const std::string matrixlocationName[ ]{"col0","col1","col2","col3"};
			for(int i = 0;i<4;i++ )
			{
				GLuint matrixLocation = glGetAttribLocation(this->getGeometry()->getShader()->getProgram( ), matrixlocationName[i].c_str());
				if (matrixLocation == static_cast<GLuint>(-1))
				{
					continue;
				}
				glEnableVertexAttribArray(matrixLocation);
				glVertexAttribPointer(matrixLocation,4, GL_FLOAT,GL_FALSE,sizeof(glm::mat4),(void*)(sizeof(float) * i * 4));
				glVertexAttribDivisor(matrixLocation, 1);	//一人一次实例数据
			}
			glBindVertexArray(0);
		}
		~InstancedMesh( ) override
		{
			if (!mBorrowed && mMatrixVbo != 0)
			{
				glDeleteBuffers(1, &mMatrixVbo);
				mMatrixVbo = 0;
			}
		}
		// Render slots retain the source VBO owner but never mutate its CPU
		// state. Only the consumer can touch the VAO and upload this copy.
		struct ProxyTag {};
		InstancedMesh(ProxyTag, const InstancedMesh& source)
			: Mesh(source), mBorrowed(true) {}
		void freezeInstances(const InstancedMesh& source)
		{
			mMatrixCapacity = source.mMatrixCapacity;
			mMatrixVbo = source.mMatrixVbo;
			mInstanceCount = source.mInstanceCount;
			mMatricesUpdateState = source.mMatricesUpdateState;
			// Only the compact stream is consumed by the renderer. Picking
			// uses the separately frozen GT stable indices and matrices.
			mVisibleMatrices = source.mVisibleMatrices;
			mInstanceRevision = source.mInstanceRevision;
			mInstanceSetEpoch = source.mInstanceSetEpoch;
			mVisibleRevision = source.mVisibleRevision;
			mUploadedVisibleCount = mMatrixCapacity;
		}
		size_t frozenUploadBytes() const { return sizeof(glm::mat4) * mMatrixCapacity; }
		void uploadFrozenInstances() { if (mBorrowed) uploadVisibleMatrices(); }
		inline static thread_local bool deferVisibleUploads = false;
		InstancedMesh(const InstancedMesh&) = delete;
		InstancedMesh& operator=(const InstancedMesh&) = delete;

		// Uploads a (possibly compacted) matrix list and sets the draw instance
		// count. Legacy callers pass the visible matrices only; they are treated
		// as a fresh stable set with an identity visible mapping, which keeps the
		// old rendering behaviour (belt capture included) bit-identical.
		void uploadMatrices(const std::vector<glm::mat4>& matrices)
		{
			// Legacy compat: the visible list doubles as the stable set, truncated
			// to the allocated capacity (the old code clamped silently, and older
			// callers relied on that).
			std::vector<glm::mat4> stable = matrices;
			if (stable.size() > mMatrixCapacity)
			{
				stable.resize(mMatrixCapacity);
			}
			setInstanceSetInternal(stable, false);
			std::vector<std::uint32_t> identity(stable.size());
			for (std::size_t index = 0; index < identity.size(); ++index)
			{
				identity[index] = static_cast<std::uint32_t>(index);
			}
			setVisibleInstancesInternal(identity, false);
			uploadVisibleMatrices();
		}

		// Fast path for callers (solar belt) that already hold the compacted
		// visible list: observably identical to uploadMatrices(visibleMatrices)
		// for a non-empty list -- stable set = the list truncated to capacity,
		// identity visible mapping, VBO front slots = the list and the rest
		// zero, instanceSetEpoch untouched, instanceRevision/visibleRevision
		// bumped, last error cleared, instanceCount = n -- without the
		// intermediate stable/identity/next copies or a full-capacity fill.
		// An empty list (n = 0) is accepted as a "draw nothing" upload that
		// keeps the same contract: stable/visible lists become empty,
		// instanceCount = 0, the previous visible VBO prefix is cleared (whole
		// VBO zero because the tail is already zero), the revision bumps and
		// the epoch is kept. The legacy path instead rejects empty with
		// "instance-empty" and keeps the previous visible matrices.
		void uploadVisibleMatricesDirect(const std::vector<glm::mat4>& visibleMatrices)
		{
			const unsigned int count = std::min<unsigned int>(
				static_cast<unsigned int>(visibleMatrices.size()),
				mMatrixCapacity);
			mInstanceMatrices.assign(visibleMatrices.begin(), visibleMatrices.begin() + count);
			mVisibleMatrices.assign(visibleMatrices.begin(), visibleMatrices.begin() + count);
			mVisibleInstanceIndices.resize(count);
			for (unsigned int index = 0; index < count; ++index)
			{
				mVisibleInstanceIndices[index] = index;
			}
			mInstanceCount = count;
			++mInstanceRevision;
			++mVisibleRevision;
			mLastError.clear();
			uploadVisibleMatrices();
		}

		// Rebuilds the stable instance set (archive load, whole-belt rebuild).
		// Bumps instanceSetEpoch and instanceRevision; rejects over capacity.
		bool setInstanceSet(const std::vector<glm::mat4>& stableMatrices)
		{
			if (stableMatrices.size() > mMatrixCapacity || stableMatrices.size() > kMaxInstances)
			{
				mLastError = "instance-overflow: " + std::to_string(stableMatrices.size())
					+ " > capacity " + std::to_string(mMatrixCapacity);
				return false;
			}
			setInstanceSetInternal(stableMatrices, true);
			std::vector<std::uint32_t> identity(stableMatrices.size());
			for (std::size_t index = 0; index < identity.size(); ++index)
			{
				identity[index] = static_cast<std::uint32_t>(index);
			}
			setVisibleInstancesInternal(identity, true);
			uploadVisibleMatrices();
			return true;
		}

		// Selects/reorders the visible subset without changing instance identity.
		// Does not bump instanceSetEpoch; bumps instanceRevision only when the
		// uploaded matrix content actually changes.
		bool setVisibleInstances(const std::vector<std::uint32_t>& stableIndices)
		{
			return setVisibleInstancesInternal(stableIndices, true);
		}

		// Stable-indexed CPU snapshot (read only).
		const std::vector<glm::mat4>& getCpuInstanceMatrices() const { return mInstanceMatrices; }
		const std::vector<std::uint32_t>& getVisibleInstanceIndices() const { return mVisibleInstanceIndices; }
		const std::vector<glm::mat4>& getVisibleMatrices() const { return mVisibleMatrices; }
		unsigned int getStableInstanceCount() const { return static_cast<unsigned int>(mInstanceMatrices.size()); }
		std::uint64_t getInstanceRevision() const { return mInstanceRevision; }
		std::uint64_t getInstanceSetEpoch() const { return mInstanceSetEpoch; }
		// ISS-E37: bumped whenever the visible index list (or the visible
		// matrices derived from it) changes, so the editor pick cache can tell a
		// visibility-only edit apart from unchanged instance data.
		std::uint64_t getVisibleRevision() const { return mVisibleRevision; }
		const std::string& getLastError() const { return mLastError; }
		// Maps an uploaded slot back to its stable index, or returns false when the
		// slot is out of the visible range.
		bool getStableIndexForVisibleSlot(unsigned int slot, unsigned int* stableIndex) const
		{
			if (slot >= mVisibleInstanceIndices.size() || stableIndex == nullptr)
			{
				return false;
			}
			*stableIndex = mVisibleInstanceIndices[slot];
			return true;
		}
		// Marks the stable matrices as changed (legacy loaders write
		// mInstanceMatrices directly and then call updateMatrices()).
		void markInstanceMatricesChanged() { ++mInstanceRevision; }

		void updateMatrices( );
		void setMatrixVbo(unsigned int value );
		void setInstanceCount(unsigned int value);
		void setMatricesUpdateState(int value);
		int getMatricesUpdateState( ) const;
		unsigned int getMatrixVbo( ) const;
		unsigned int getInstanceCount( ) const;
		// Sorts the *visible upload order* back-to-front; stable indices keep
		// their identity.
		void sortMatrix(glm::mat4 viewMatrix);
		std::vector<glm::mat4> mInstanceMatrices;
	private:
		void setInstanceSetInternal(const std::vector<glm::mat4>& stableMatrices, bool rebuild)
		{
			mInstanceMatrices = stableMatrices;
			if (rebuild)
			{
				++mInstanceSetEpoch;
			}
			++mInstanceRevision;
			++mVisibleRevision;
			mLastError.clear();
		}
		bool setVisibleInstancesInternal(const std::vector<std::uint32_t>& stableIndices, bool allowEmpty)
		{
			if (stableIndices.size() > mMatrixCapacity || stableIndices.size() > kMaxInstances)
			{
				mLastError = "instance-overflow: visible " + std::to_string(stableIndices.size())
					+ " > capacity " + std::to_string(mMatrixCapacity);
				return false;
			}
			if (stableIndices.empty() && !allowEmpty)
			{
				mLastError = "instance-empty";
				return false;
			}
			for (const std::uint32_t stableIndex : stableIndices)
			{
				if (stableIndex >= mInstanceMatrices.size())
				{
					mLastError = "instance-index-out-of-range: " + std::to_string(stableIndex);
					return false;
				}
			}
			std::vector<glm::mat4> next;
			next.reserve(stableIndices.size());
			for (const std::uint32_t stableIndex : stableIndices)
			{
				next.push_back(mInstanceMatrices[stableIndex]);
			}
			if (next != mVisibleMatrices)
			{
				++mInstanceRevision;
			}
			mVisibleInstanceIndices = stableIndices;
			++mVisibleRevision;
			mVisibleMatrices = std::move(next);
			mInstanceCount = static_cast<unsigned int>(mVisibleInstanceIndices.size());
			mLastError.clear();
			return true;
		}
		void uploadVisibleMatrices()
		{
			if (deferVisibleUploads || mMatrixVbo == 0 || mMatrixCapacity == 0)
			{
				return;
			}
			// M4 upload probe: every path that touches the instance VBO passes
			// through here, so a CPU-only preparation can prove it never did.
			GL_RUNTIME::recordInstanceUploadAttempt();
			// Tail-only clear: the VBO starts zeroed (constructor glBufferData)
			// and every write keeps slots [mUploadedVisibleCount, capacity)
			// zero, so only the previously uploaded prefix can hold stale
			// data. Copy nothing into a full-capacity staging buffer: upload
			// the visible prefix straight from mVisibleMatrices and zero just
			// the slots that used to be visible when the list shrank. VBO
			// content stays element-wise identical to the old full fill.
			if (mZeroScratch.size() != mMatrixCapacity)
			{
				mZeroScratch.assign(mMatrixCapacity, glm::mat4(0.0f));
			}
			unsigned int previouslyUploaded = mUploadedVisibleCount;
			if (mLastUploadedVbo != mMatrixVbo)
			{
				// A different (or not yet uploaded) VBO has unknown content:
				// treat every slot as dirty.
				previouslyUploaded = mMatrixCapacity;
				mLastUploadedVbo = mMatrixVbo;
			}
			const unsigned int visibleCount = std::min<unsigned int>(
				static_cast<unsigned int>(mVisibleMatrices.size()),
				mMatrixCapacity);
			glBindBuffer(GL_ARRAY_BUFFER, mMatrixVbo);
			if (visibleCount > 0)
			{
				glBufferSubData(
					GL_ARRAY_BUFFER,
					0,
					sizeof(glm::mat4) * visibleCount,
					mVisibleMatrices.data()
				);
			}
			if (previouslyUploaded > visibleCount)
			{
				// Zero the stale prefix AND make sure any unknown dirty slots
				// (guarded VBO change) are cleared too.
				glBufferSubData(
					GL_ARRAY_BUFFER,
					sizeof(glm::mat4) * visibleCount,
					sizeof(glm::mat4) * (previouslyUploaded - visibleCount),
					mZeroScratch.data()
				);
			}
			glBindBuffer(GL_ARRAY_BUFFER, 0);
			mUploadedVisibleCount = visibleCount;
		}

		bool mBorrowed{ false };
		unsigned int	mInstanceCount{ 0 };
		unsigned int	mMatrixVbo{ 0 };
		unsigned int	mMatrixCapacity{ 0 };
		unsigned int	mUploadedVisibleCount{ 0 };
		unsigned int	mLastUploadedVbo{ 0 };
		std::vector<glm::mat4> mZeroScratch{};
		std::vector<glm::mat4> mVisibleMatrices{};
		std::vector<std::uint32_t> mVisibleInstanceIndices{};
		std::uint64_t	mInstanceRevision{ 1 };
		std::uint64_t	mInstanceSetEpoch{ 1 };
		std::uint64_t	mVisibleRevision{ 1 };
		std::string		mLastError{};
		//1 : uniformway, 0 : attribway
		int				mMatricesUpdateState = 1;
	};
}
