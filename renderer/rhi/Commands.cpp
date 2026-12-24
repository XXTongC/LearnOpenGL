#include "Commands.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace GL_RHI
{
	namespace
	{
		struct SubKey
		{
			Handle handle{};
			Version version{ 0 };
			std::uint32_t mip{ 0 };
			std::uint32_t layer{ 0 };
			bool operator==(const SubKey& other) const
			{
				return handle == other.handle && version == other.version && mip == other.mip && layer == other.layer;
			}
		};

		bool containsKey(const std::vector<SubKey>& list, const SubKey& key)
		{
			for (const SubKey& k : list) if (k == key) return true;
			return false;
		}

		bool containsLease(const std::vector<VersionLease>& list, const VersionLease& lease)
		{
			for (const VersionLease& l : list) if (l == lease) return true;
			return false;
		}

		void addLease(std::vector<VersionLease>& list, Handle handle, Version version)
		{
			VersionLease lease{ handle, version };
			if (!containsLease(list, lease)) list.push_back(lease);
		}

		bool isPowerOfTwoSamples(std::uint32_t s) { return s == 1 || s == 2 || s == 4 || s == 8; }

		bool regionFits(const RectI& region, std::uint32_t width, std::uint32_t height)
		{
			if (region.width == 0 || region.height == 0) return false;
			if (region.x < 0 || region.y < 0) return false;
			const std::int64_t x = region.x;
			const std::int64_t y = region.y;
			return x + static_cast<std::int64_t>(region.width) <= static_cast<std::int64_t>(width)
				&& y + static_cast<std::int64_t>(region.height) <= static_cast<std::int64_t>(height);
		}

		Status sliceFits(std::uint64_t offset, std::uint64_t bytes, std::uint64_t size, const char* what)
		{
			if (offset > size || bytes > size - offset)
			{
				return Status::failure(ErrorCode::InvalidSlice, std::string(what) + " exceeds its owner");
			}
			return Status::success();
		}
	}

	CommandKind commandKindOf(const Command& command)
	{
		switch (command.payload.index())
		{
		case 0: return CommandKind::Empty;
		case 1: return CommandKind::BeginPass;
		case 2: return CommandKind::EndPass;
		case 3: return CommandKind::BindPipeline;
		case 4: return CommandKind::BindGeometry;
		case 5: return CommandKind::BindMaterial;
		case 6: return CommandKind::BindConstants;
		case 7: return CommandKind::Draw;
		case 8: return CommandKind::Upload;
		case 9: return CommandKind::Resolve;
		case 10: return CommandKind::Composite;
		case 11: return CommandKind::UiState;
		case 12: return CommandKind::Capture;
		case 13: return CommandKind::Present;
		default: return CommandKind::Empty;
		}
	}

	// -----------------------------------------------------------------------
	// validate()
	// -----------------------------------------------------------------------

	namespace
	{
		struct Validator
		{
			const Commands& commands;
			const RegistryView& reg;
			ValidationReport rep{};

			std::vector<SubKey> written;  // subresources written earlier in this list
			std::vector<SubKey> uploaded; // versions uploaded earlier in this list

			bool passOpen{ false };
			PassId passId{ 0 };
			Id passViewId{ 0 };
			bool hasDepth{ false };
			bool hasPipeline{ false };
			bool hasGeometry{ false };
			bool hasMaterial{ false };
			bool hasConstants{ false };
			std::vector<AccessDecl> decls;
			std::vector<SubKey> passReads;
			std::vector<SubKey> passWrites;
			bool seenComposite{ false };
			bool seenUi{ false };
			bool presentSeen{ false };
			std::uint32_t presentIndex{ 0 };

			Validator(const Commands& c, const RegistryView& r) : commands(c), reg(r) {}

			Status fail(ErrorCode code, std::uint32_t index, std::string detail)
			{
				rep.ok = false;
				return Status::failure(code, std::move(detail), index);
			}

			bool hasDecl(const SubKey& key, AccessFlags flag) const
			{
				for (const AccessDecl& d : decls)
				{
					if (d.ref.handle == key.handle && d.ref.version == key.version && d.mip == key.mip && d.layer == key.layer
						&& hasAccess(d.flags, flag))
					{
						return true;
					}
				}
				return false;
			}

			bool declBoth(const SubKey& key) const
			{
				return hasDecl(key, AccessFlags::Read) && hasDecl(key, AccessFlags::Write);
			}

			// Check one resource reference against the registry snapshot.
			Status checkRef(const ResourceRef& ref, std::uint32_t index, const char* what, bool textureOnly, bool requireInitialized)
			{
				if (!ref.valid()) return fail(ErrorCode::InvalidCommand, index, std::string(what) + " reference is empty");
				const ResourceInfo* info = reg.find(ref.handle);
				if (info == nullptr) return fail(ErrorCode::StaleHandle, index, std::string(what) + " handle is stale");
				if (info->retiring) return fail(ErrorCode::ResourceRetiring, index, std::string(what) + " resource is retiring");
				const VersionInfo* v = reg.findVersion(ref.handle, ref.version);
				if (v == nullptr || v->state == VersionState::Retired || v->retired)
				{
					return fail(ErrorCode::StaleVersion, index, std::string(what) + " version is stale");
				}
				if (textureOnly && info->kind != ResourceKind::Texture)
				{
					return fail(ErrorCode::WrongResourceKind, index, std::string(what) + " must be a Texture");
				}
				const SubKey key{ ref.handle, ref.version, 0, 0 };
				const bool uploadedHere = containsKey(uploaded, key);
				if (v->state == VersionState::PendingUpload && !uploadedHere)
				{
					return fail(ErrorCode::VersionNotReady, index, std::string(what) + " version is pending upload");
				}
				if (v->state == VersionState::Uploading && !uploadedHere)
				{
					return fail(ErrorCode::VersionUploadInFlight, index, std::string(what) + " version has an upload in flight");
				}
				if (requireInitialized)
				{
					if (!v->initialized && !uploadedHere && !containsKey(written, key))
					{
						return fail(ErrorCode::ReadUninitialized, index, std::string(what) + " version is not initialized");
					}
				}
				return Status::success();
			}

			// Record an access inside the open pass: declaration coverage (for
			// non-attachment accesses), feedback-loop check, then state update.
			Status applyAccess(const SubKey& key, AccessFlags flags, bool attachment, std::uint32_t index, const char* what)
			{
				if (!attachment)
				{
					if (hasAccess(flags, AccessFlags::Read) && !hasDecl(key, AccessFlags::Read))
					{
						return fail(ErrorCode::UndeclaredAccess, index, std::string(what) + " read is not declared in BeginPass access");
					}
					if (hasAccess(flags, AccessFlags::Write) && !hasDecl(key, AccessFlags::Write))
					{
						return fail(ErrorCode::UndeclaredAccess, index, std::string(what) + " write is not declared in BeginPass access");
					}
				}
				if (hasAccess(flags, AccessFlags::Read) && containsKey(passWrites, key) && !declBoth(key))
				{
					return fail(ErrorCode::FeedbackLoop, index, std::string(what) + " reads a subresource written by this pass without declaring ReadWrite");
				}
				if (hasAccess(flags, AccessFlags::Write) && containsKey(passReads, key) && !declBoth(key))
				{
					return fail(ErrorCode::FeedbackLoop, index, std::string(what) + " writes a subresource read by this pass without declaring ReadWrite");
				}
				if (hasAccess(flags, AccessFlags::Read)) passReads.push_back(key);
				if (hasAccess(flags, AccessFlags::Write))
				{
					passWrites.push_back(key);
					if (!containsKey(written, key)) written.push_back(key);
				}
				return Status::success();
			}

			Status checkTopLevel(std::uint32_t index, const char* what) const
			{
				if (passOpen)
				{
					return const_cast<Validator*>(this)->fail(ErrorCode::NotTopLevel, index, std::string(what) + " is not allowed inside an open pass");
				}
				return Status::success();
			}

			Status beginPass(const BeginPassCmd& cmd, std::uint32_t index)
			{
				if (passOpen)
				{
					return fail(ErrorCode::PassNested, index, "BeginPass " + std::to_string(cmd.pass) + " inside open pass " + std::to_string(passId));
				}
				if (cmd.pass == 0) return fail(ErrorCode::InvalidCommand, index, "pass id is zero");
				if (cmd.viewId == 0) return fail(ErrorCode::InvalidCommand, index, "pass viewId is zero");
				if (cmd.viewport.width == 0 || cmd.viewport.height == 0) return fail(ErrorCode::InvalidCommand, index, "pass viewport is empty");
				if (cmd.colors.empty()) return fail(ErrorCode::InvalidCommand, index, "pass has no color attachment");
				if (cmd.colors.size() > kMaxColorAttachments) return fail(ErrorCode::InvalidCommand, index, "pass has too many color attachments");
				if (cmd.depth.handle.slot == 0 && !cmd.depth.valid() && cmd.depth.version != 0)
				{
					return fail(ErrorCode::InvalidCommand, index, "depth reference is empty");
				}
				const bool depthPresent = cmd.depth.valid();
				const bool clearColor = hasClear(cmd.clear.flags, ClearFlags::Color);
				const bool clearDepth = hasClear(cmd.clear.flags, ClearFlags::Depth);
				const bool clearStencil = hasClear(cmd.clear.flags, ClearFlags::Stencil);
				if ((clearDepth || clearStencil) && !depthPresent)
				{
					return fail(ErrorCode::AttachmentMismatch, index, "depth/stencil clear without a depth attachment");
				}
				// Validate every attachment before mutating pass state.
				for (std::size_t i = 0; i < cmd.colors.size(); ++i)
				{
					const ResourceRef& c = cmd.colors[i];
					Status st = checkRef(c, index, "color attachment", true, false);
					if (!st.ok) return st;
					const ResourceInfo* info = reg.find(c.handle);
					if (!info->desc.colorAttachment || info->desc.depthAttachment || !isColorFormat(info->desc.format))
					{
						return fail(ErrorCode::AttachmentMismatch, index, "color attachment is not a color-format color texture");
					}
					for (std::size_t j = 0; j < i; ++j)
					{
						if (cmd.colors[j].handle == c.handle)
						{
							return fail(ErrorCode::AttachmentConflict, index, "duplicate color attachment handle");
						}
					}
				}
				if (depthPresent)
				{
					Status st = checkRef(cmd.depth, index, "depth attachment", true, false);
					if (!st.ok) return st;
					const ResourceInfo* info = reg.find(cmd.depth.handle);
					if (!info->desc.depthAttachment || !isDepthFormat(info->desc.format))
					{
						return fail(ErrorCode::AttachmentMismatch, index, "depth attachment is not a depth-format depth texture");
					}
					for (const ResourceRef& c : cmd.colors)
					{
						if (c.handle == cmd.depth.handle)
						{
							return fail(ErrorCode::AttachmentConflict, index, "depth attachment is also a color attachment");
						}
					}
				}
				// Declarations: live resources, mip 0 / layer 0 only, nonzero flags.
				for (const AccessDecl& d : cmd.access)
				{
					if (!d.ref.valid()) return fail(ErrorCode::InvalidCommand, index, "access declaration reference is empty");
					if (d.flags == AccessFlags::None) return fail(ErrorCode::InvalidCommand, index, "access declaration has no flags");
					if (d.mip != 0 || d.layer != 0) return fail(ErrorCode::InvalidCommand, index, "only mip 0 / layer 0 is addressable");
					const ResourceInfo* info = reg.find(d.ref.handle);
					if (info == nullptr) return fail(ErrorCode::StaleHandle, index, "access declaration handle is stale");
					const VersionInfo* v = reg.findVersion(d.ref.handle, d.ref.version);
					if (v == nullptr || v->state == VersionState::Retired || v->retired)
					{
						return fail(ErrorCode::StaleVersion, index, "access declaration version is stale");
					}
				}

				// Commit pass state.
				passOpen = true;
				passId = cmd.pass;
				passViewId = cmd.viewId;
				hasDepth = depthPresent;
				hasPipeline = false;
				hasGeometry = false;
				hasMaterial = false;
				hasConstants = false;
				decls = cmd.access;
				passReads.clear();
				passWrites.clear();
				++rep.passCount;

				// Attachments are implicit writes of the pass (no declaration
				// required); they count toward the feedback-loop check.
				for (const ResourceRef& c : cmd.colors)
				{
					const SubKey key{ c.handle, c.version, 0, 0 };
					passWrites.push_back(key);
					if (!containsKey(written, key)) written.push_back(key);
				}
				if (depthPresent)
				{
					const SubKey key{ cmd.depth.handle, cmd.depth.version, 0, 0 };
					passWrites.push_back(key);
					if (!containsKey(written, key)) written.push_back(key);
				}
				// Declared accesses are pass-scoped reads/writes beyond the
				// implicit attachment writes. A declaration that reads a
				// subresource the pass writes (e.g. sampling the scene color
				// while rendering into it) is a feedback loop unless the pass
				// declares both Read and Write for that subresource.
				for (const AccessDecl& d : cmd.access)
				{
					const SubKey key{ d.ref.handle, d.ref.version, 0, 0 };
					if (hasAccess(d.flags, AccessFlags::Read))
					{
						if (containsKey(passWrites, key) && !declBoth(key))
						{
							return fail(ErrorCode::FeedbackLoop, index, "pass declares a read of a subresource it writes without declaring ReadWrite");
						}
						passReads.push_back(key);
					}
					if (hasAccess(d.flags, AccessFlags::Write))
					{
						if (containsKey(passReads, key) && !declBoth(key))
						{
							return fail(ErrorCode::FeedbackLoop, index, "pass declares a write of a subresource it reads without declaring ReadWrite");
						}
						passWrites.push_back(key);
					}
				}
				(void)clearColor;
				return Status::success();
			}

			Status endPass(const EndPassCmd& cmd, std::uint32_t index)
			{
				if (!passOpen) return fail(ErrorCode::PassNotOpen, index, "EndPass without an open pass");
				if (cmd.pass != passId)
				{
					return fail(ErrorCode::PassMismatch, index, "EndPass " + std::to_string(cmd.pass) + " does not match open pass " + std::to_string(passId));
				}
				passOpen = false;
				passId = 0;
				passViewId = 0;
				hasDepth = false;
				hasPipeline = false;
				hasGeometry = false;
				hasMaterial = false;
				hasConstants = false;
				decls.clear();
				passReads.clear();
				passWrites.clear();
				return Status::success();
			}

			Status bindResource(const ResourceRef& ref, ResourceKind required, std::uint32_t index, const char* what)
			{
				if (!passOpen) return fail(ErrorCode::NotInPass, index, std::string(what) + " outside an open pass");
				if (!ref.valid()) return fail(ErrorCode::InvalidCommand, index, std::string(what) + " reference is empty");
				const ResourceInfo* info = reg.find(ref.handle);
				if (info == nullptr) return fail(ErrorCode::StaleHandle, index, std::string(what) + " handle is stale");
				if (info->retiring) return fail(ErrorCode::ResourceRetiring, index, std::string(what) + " resource is retiring");
				if (info->kind != required) return fail(ErrorCode::WrongResourceKind, index, std::string(what) + " has the wrong resource kind");
				const VersionInfo* v = reg.findVersion(ref.handle, ref.version);
				if (v == nullptr || v->state == VersionState::Retired || v->retired)
				{
					return fail(ErrorCode::StaleVersion, index, std::string(what) + " version is stale");
				}
				const SubKey key{ ref.handle, ref.version, 0, 0 };
				if (v->state == VersionState::PendingUpload && !containsKey(uploaded, key))
				{
					return fail(ErrorCode::VersionNotReady, index, std::string(what) + " version is pending upload");
				}
				if (v->state == VersionState::Uploading && !containsKey(uploaded, key))
				{
					return fail(ErrorCode::VersionUploadInFlight, index, std::string(what) + " version has an upload in flight");
				}
				return Status::success();
			}

			Status bindPipeline(const BindPipelineCmd& cmd, std::uint32_t index)
			{
				Status st = bindResource(cmd.pipeline, ResourceKind::Pipeline, index, "pipeline");
				if (st.ok) hasPipeline = true;
				return st;
			}
			Status bindGeometry(const BindGeometryCmd& cmd, std::uint32_t index)
			{
				Status st = bindResource(cmd.geometry, ResourceKind::Geometry, index, "geometry");
				if (st.ok) hasGeometry = true;
				return st;
			}
			Status bindMaterial(const BindMaterialCmd& cmd, std::uint32_t index)
			{
				Status st = bindResource(cmd.material, ResourceKind::Material, index, "material");
				if (st.ok) hasMaterial = true;
				return st;
			}

			Status bindConstants(const BindConstantsCmd& cmd, std::uint32_t index)
			{
				if (!passOpen) return fail(ErrorCode::NotInPass, index, "constants binding outside an open pass");
				if (!cmd.buffer.valid()) return fail(ErrorCode::InvalidCommand, index, "constants buffer reference is empty");
				const ResourceInfo* info = reg.find(cmd.buffer.handle);
				if (info == nullptr) return fail(ErrorCode::StaleHandle, index, "constants buffer handle is stale");
				if (info->retiring) return fail(ErrorCode::ResourceRetiring, index, "constants buffer is retiring");
				if (info->kind != ResourceKind::Buffer) return fail(ErrorCode::WrongResourceKind, index, "constants binding must be a Buffer");
				const VersionInfo* v = reg.findVersion(cmd.buffer.handle, cmd.buffer.version);
				if (v == nullptr || v->state == VersionState::Retired || v->retired)
				{
					return fail(ErrorCode::StaleVersion, index, "constants buffer version is stale");
				}
				const SubKey key{ cmd.buffer.handle, cmd.buffer.version, 0, 0 };
				if (v->state == VersionState::PendingUpload && !containsKey(uploaded, key))
				{
					return fail(ErrorCode::VersionNotReady, index, "constants buffer version is pending upload");
				}
				if (v->state == VersionState::Uploading && !containsKey(uploaded, key))
				{
					return fail(ErrorCode::VersionUploadInFlight, index, "constants buffer version has an upload in flight");
				}
				if (cmd.size == 0) return fail(ErrorCode::InvalidSlice, index, "constants slice is empty");
				Status st = sliceFits(cmd.offset, cmd.size, info->desc.sizeBytes, "constants slice");
				if (!st.ok)
				{
					st.commandIndex = index;
					return st;
				}
				hasConstants = true;
				++rep.constantsCount;
				return Status::success();
			}

			Status upload(const UploadCmd& cmd, std::uint32_t index)
			{
				if (passOpen) return fail(ErrorCode::NotTopLevel, index, "Upload is not allowed inside an open pass");
				if (!cmd.target.valid()) return fail(ErrorCode::InvalidCommand, index, "upload target reference is empty");
				const ResourceInfo* info = reg.find(cmd.target.handle);
				if (info == nullptr) return fail(ErrorCode::StaleHandle, index, "upload target handle is stale");
				if (info->retiring) return fail(ErrorCode::ResourceRetiring, index, "upload target is retiring");
				if (info->kind != ResourceKind::Buffer && info->kind != ResourceKind::Texture && info->kind != ResourceKind::Geometry)
				{
					return fail(ErrorCode::WrongResourceKind, index, "upload target must be a Buffer, Texture or Geometry");
				}
				const VersionInfo* v = reg.findVersion(cmd.target.handle, cmd.target.version);
				if (v == nullptr || v->state == VersionState::Retired || v->retired)
				{
					return fail(ErrorCode::StaleVersion, index, "upload target version is stale");
				}
				if (v->state == VersionState::Uploading) return fail(ErrorCode::VersionUploadInFlight, index, "upload target version already has an upload in flight");
				if (v->state != VersionState::PendingUpload) return fail(ErrorCode::VersionNotWritable, index, "upload target version is not pending upload");
				if (cmd.bytes == 0) return fail(ErrorCode::InvalidSlice, index, "upload slice is empty");
				if (cmd.blockIndex >= commands.blocks.size()) return fail(ErrorCode::InvalidSlice, index, "upload block index is out of range");
				Status st = sliceFits(cmd.blockOffset, cmd.bytes, commands.blocks[cmd.blockIndex].size(), "upload slice");
				if (!st.ok)
				{
					st.commandIndex = index;
					return st;
				}
				const std::uint64_t targetSize = resourceByteSize(info->desc);
				if (cmd.targetOffset > targetSize || cmd.bytes > targetSize - cmd.targetOffset)
				{
					return fail(ErrorCode::UploadOutOfBounds, index, "upload slice exceeds the target resource size");
				}
				const SubKey key{ cmd.target.handle, cmd.target.version, 0, 0 };
				if (!containsKey(uploaded, key)) uploaded.push_back(key);
				++rep.uploadCount;
				rep.uploadBytes += cmd.bytes;
				return Status::success();
			}

			Status draw(const DrawCmd& cmd, std::uint32_t index)
			{
				if (!passOpen) return fail(ErrorCode::NotInPass, index, "Draw outside an open pass");
				if (!hasPipeline) return fail(ErrorCode::DrawWithoutPipeline, index, "Draw without a bound pipeline");
				if (!hasGeometry) return fail(ErrorCode::DrawWithoutGeometry, index, "Draw without bound geometry");
				if (!hasMaterial) return fail(ErrorCode::DrawWithoutMaterial, index, "Draw without a bound material");
				return drawWithGeometry(cmd, index);
			}

			// The bound geometry reference is kept by draw(); see the small
			// binding cache below (set by bindGeometry).
			ResourceRef boundGeometry{};

			Status drawWithGeometry(const DrawCmd& cmd, std::uint32_t index)
			{
				const ResourceInfo* ginfo = reg.find(boundGeometry.handle);
				if (ginfo == nullptr) return fail(ErrorCode::DrawWithoutGeometry, index, "bound geometry is not live");
				const VersionInfo* gver = reg.findVersion(boundGeometry.handle, boundGeometry.version);
				if (gver == nullptr) return fail(ErrorCode::StaleVersion, index, "bound geometry version is stale");
				const ResourceDesc& gdesc = ginfo->desc;

				if (cmd.indexCount == 0) return fail(ErrorCode::DrawInvalidIndexRange, index, "indexCount is zero");
				if (cmd.indexOffset > gdesc.indexCount || cmd.indexCount > gdesc.indexCount - cmd.indexOffset)
				{
					return fail(ErrorCode::DrawInvalidIndexRange, index, "index range exceeds the geometry index count");
				}
				if (cmd.indexType == IndexType::UInt16)
				{
					if (gdesc.indexElementSize != 2) return fail(ErrorCode::DrawIndexTypeMismatch, index, "UInt16 indices need 2-byte geometry indices");
				}
				else if (gdesc.indexElementSize != 4)
				{
					return fail(ErrorCode::DrawIndexTypeMismatch, index, "UInt32 indices need 4-byte geometry indices");
				}
				switch (cmd.topology)
				{
				case PrimitiveTopology::TriangleList:
					if (cmd.indexCount % 3 != 0) return fail(ErrorCode::DrawInvalidIndexRange, index, "triangle list needs a multiple of 3 indices");
					break;
				case PrimitiveTopology::TriangleStrip:
					if (cmd.indexCount < 3) return fail(ErrorCode::DrawInvalidIndexRange, index, "triangle strip needs at least 3 indices");
					break;
				case PrimitiveTopology::LineList:
					if (cmd.indexCount < 2 || cmd.indexCount % 2 != 0) return fail(ErrorCode::DrawInvalidIndexRange, index, "line list needs an even index count of at least 2");
					break;
				case PrimitiveTopology::PointList:
					break;
				default:
					return fail(ErrorCode::DrawInvalidIndexRange, index, "unknown primitive topology");
				}

				if (cmd.instanceCount == 0)
				{
					SkipRecord skip{ index, SkipReason::ZeroInstances, passId, passViewId };
					rep.skips.push_back(skip);
					++rep.drawSkipped;
					return Status::success();
				}
				if (gdesc.instanceCapacity == 0)
				{
					if (cmd.instanceCount > 1 || cmd.instanceOffset != 0)
					{
						return fail(ErrorCode::DrawInvalidInstanceRange, index, "geometry has no instance capacity");
					}
				}
				else if (cmd.instanceOffset > gdesc.instanceCapacity || cmd.instanceCount > gdesc.instanceCapacity - cmd.instanceOffset)
				{
					return fail(ErrorCode::DrawInvalidInstanceRange, index, "instance range exceeds the geometry instance capacity");
				}
				if (!hasDepth)
				{
					SkipRecord skip{ index, SkipReason::NoSceneDepth, passId, passViewId };
					rep.skips.push_back(skip);
					++rep.drawSkipped;
					return Status::success();
				}
				++rep.drawCount;
				if (cmd.instanceCount > 1) ++rep.instanceDrawCount;
				return Status::success();
			}

			Status resolve(const ResolveCmd& cmd, std::uint32_t index)
			{
				if (!isPowerOfTwoSamples(cmd.samples) || cmd.samples < 2)
				{
					return fail(ErrorCode::ResolveInvalid, index, "resolve needs samples 2, 4 or 8");
				}
				// Phase 1: both references must exist and be textures. Structural
				// resolve rules (color target, format, size, region, aliasing) come
				// before the contents/initialization state of the source, so a
				// structurally invalid resolve reports ResolveInvalid even when its
				// source has not been initialized yet.
				Status refStatus = checkRef(cmd.source, index, "resolve source", true, false);
				if (!refStatus.ok) return refStatus;
				refStatus = checkRef(cmd.target, index, "resolve target", true, false);
				if (!refStatus.ok) return refStatus;
				const ResourceInfo* sinfo = reg.find(cmd.source.handle);
				const ResourceInfo* tinfo = reg.find(cmd.target.handle);
				if (!sinfo->desc.colorAttachment || sinfo->desc.depthAttachment || !isColorFormat(sinfo->desc.format))
				{
					return fail(ErrorCode::ResolveInvalid, index, "resolve source is not a color texture");
				}
				if (!tinfo->desc.colorAttachment || tinfo->desc.depthAttachment || !isColorFormat(tinfo->desc.format))
				{
					return fail(ErrorCode::ResolveInvalid, index, "resolve target is not a color texture");
				}
				if (sinfo->desc.format != tinfo->desc.format) return fail(ErrorCode::ResolveInvalid, index, "resolve source/target format mismatch");
				if (sinfo->desc.width != tinfo->desc.width || sinfo->desc.height != tinfo->desc.height)
				{
					return fail(ErrorCode::ResolveInvalid, index, "resolve source/target size mismatch");
				}
				if (!regionFits(cmd.region, sinfo->desc.width, sinfo->desc.height))
				{
					return fail(ErrorCode::ResolveInvalid, index, "resolve region is empty or exceeds the textures");
				}
				if (cmd.source.handle == cmd.target.handle && cmd.source.version == cmd.target.version)
				{
					return fail(ErrorCode::ResolveInvalid, index, "resolve source and target are the same subresource");
				}
				// Phase 2: access declarations / feedback loops for accesses made
				// inside an open pass; outside a pass only the write bookkeeping.
				if (passOpen)
				{
					Status st = applyAccess(SubKey{ cmd.source.handle, cmd.source.version, 0, 0 }, AccessFlags::Read, false, index, "resolve source");
					if (!st.ok) return st;
					st = applyAccess(SubKey{ cmd.target.handle, cmd.target.version, 0, 0 }, AccessFlags::Write, false, index, "resolve target");
					if (!st.ok) return st;
				}
				else
				{
					const SubKey targetKey{ cmd.target.handle, cmd.target.version, 0, 0 };
					if (!containsKey(written, targetKey)) written.push_back(targetKey);
				}
				// Phase 3: the source contents must be defined (initial bytes, an
				// upload earlier in this list, or a write by this pass).
				refStatus = checkRef(cmd.source, index, "resolve source", true, true);
				if (!refStatus.ok) return refStatus;
				++rep.resolveCount;
				return Status::success();
			}

			Status composite(const CompositeCmd& cmd, std::uint32_t index)
			{
				if (!isPowerOfTwoSamples(cmd.samples)) return fail(ErrorCode::CompositeInvalid, index, "composite needs samples 1, 2, 4 or 8");
				// Same phase order as resolve(): references, structural rules,
				// access declarations, then the source contents state.
				Status refStatus = checkRef(cmd.source, index, "composite source", true, false);
				if (!refStatus.ok) return refStatus;
				refStatus = checkRef(cmd.target, index, "composite target", true, false);
				if (!refStatus.ok) return refStatus;
				const ResourceInfo* sinfo = reg.find(cmd.source.handle);
				const ResourceInfo* tinfo = reg.find(cmd.target.handle);
				if (!sinfo->desc.colorAttachment || sinfo->desc.depthAttachment || !isColorFormat(sinfo->desc.format))
				{
					return fail(ErrorCode::CompositeInvalid, index, "composite source is not a color texture");
				}
				if (!tinfo->desc.colorAttachment || tinfo->desc.depthAttachment || !isColorFormat(tinfo->desc.format))
				{
					return fail(ErrorCode::CompositeInvalid, index, "composite target is not a color texture");
				}
				if (sinfo->desc.width != tinfo->desc.width || sinfo->desc.height != tinfo->desc.height)
				{
					return fail(ErrorCode::CompositeInvalid, index, "composite source/target size mismatch");
				}
				if (!regionFits(cmd.region, sinfo->desc.width, sinfo->desc.height))
				{
					return fail(ErrorCode::CompositeInvalid, index, "composite region is empty or exceeds the textures");
				}
				if (cmd.source.handle == cmd.target.handle && cmd.source.version == cmd.target.version)
				{
					return fail(ErrorCode::CompositeInvalid, index, "composite source and target are the same subresource");
				}
				if (passOpen)
				{
					Status st = applyAccess(SubKey{ cmd.source.handle, cmd.source.version, 0, 0 }, AccessFlags::Read, false, index, "composite source");
					if (!st.ok) return st;
					st = applyAccess(SubKey{ cmd.target.handle, cmd.target.version, 0, 0 }, AccessFlags::Write, false, index, "composite target");
					if (!st.ok) return st;
				}
				else
				{
					const SubKey targetKey{ cmd.target.handle, cmd.target.version, 0, 0 };
					if (!containsKey(written, targetKey)) written.push_back(targetKey);
				}
				refStatus = checkRef(cmd.source, index, "composite source", true, true);
				if (!refStatus.ok) return refStatus;
				seenComposite = true;
				++rep.compositeCount;
				return Status::success();
			}

			Status uiState(const UiStateCmd& cmd, std::uint32_t index)
			{
				Status top = checkTopLevel(index, "UiState");
				if (!top.ok) return top;
				if (!seenComposite) return fail(ErrorCode::UiBeforeComposite, index, "UI state requires a preceding Composite");
				if (cmd.viewId == 0) return fail(ErrorCode::InvalidCommand, index, "UI state viewId is zero");
				if (cmd.region.width == 0 || cmd.region.height == 0) return fail(ErrorCode::InvalidCommand, index, "UI state region is empty");
				seenUi = true;
				++rep.uiCount;
				return Status::success();
			}

			Status capture(const CaptureCmd& cmd, std::uint32_t index)
			{
				if (commands.frameId == 0 || cmd.frameId != commands.frameId)
				{
					return fail(ErrorCode::CaptureInvalid, index, "capture frameId does not match the command list frame");
				}
				// Same phase order as resolve(): reference/kind, structural rules and
				// capture stage sequencing, access declarations, then contents state.
				Status refStatus = checkRef(cmd.source, index, "capture source", true, false);
				if (!refStatus.ok) return refStatus;
				const ResourceInfo* sinfo = reg.find(cmd.source.handle);
				if (!sinfo->desc.colorAttachment || sinfo->desc.depthAttachment || !isColorFormat(sinfo->desc.format))
				{
					return fail(ErrorCode::CaptureInvalid, index, "capture source is not a color texture");
				}
				if (!regionFits(cmd.region, sinfo->desc.width, sinfo->desc.height))
				{
					return fail(ErrorCode::CaptureInvalid, index, "capture region is empty or exceeds the source texture");
				}
				if (cmd.stage == CaptureStage::Composite || cmd.stage == CaptureStage::AfterUi)
				{
					if (!seenComposite) return fail(ErrorCode::CaptureInvalid, index, "capture stage requires a preceding Composite");
				}
				if (cmd.stage == CaptureStage::AfterUi && !seenUi)
				{
					return fail(ErrorCode::CaptureInvalid, index, "after-ui capture requires a preceding UiState");
				}
				if (passOpen)
				{
					Status st = applyAccess(SubKey{ cmd.source.handle, cmd.source.version, 0, 0 }, AccessFlags::Read, false, index, "capture source");
					if (!st.ok) return st;
				}
				refStatus = checkRef(cmd.source, index, "capture source", true, true);
				if (!refStatus.ok) return refStatus;
				++rep.captureCount;
				return Status::success();
			}

			Status present(const PresentCmd& cmd, std::uint32_t index)
			{
				Status top = checkTopLevel(index, "Present");
				if (!top.ok) return top;
				if (cmd.viewId == 0) return fail(ErrorCode::InvalidCommand, index, "Present viewId is zero");
				if (presentSeen) return fail(ErrorCode::PresentNotLast, index, "Present appears more than once");
				presentSeen = true;
				presentIndex = index;
				++rep.presentCount;
				return Status::success();
			}

			Status run()
			{
				rep = ValidationReport{};
				rep.ok = true;
				const std::uint32_t count = static_cast<std::uint32_t>(commands.list.size());
				for (std::uint32_t i = 0; i < count; ++i)
				{
					const Command& command = commands.list[i];
					Status st;
					switch (commandKindOf(command))
					{
					case CommandKind::Empty:
						st = fail(ErrorCode::InvalidCommand, i, "empty command payload");
						break;
					case CommandKind::BeginPass:
						st = beginPass(std::get<BeginPassCmd>(command.payload), i);
						break;
					case CommandKind::EndPass:
						st = endPass(std::get<EndPassCmd>(command.payload), i);
						break;
					case CommandKind::BindPipeline:
						st = bindPipeline(std::get<BindPipelineCmd>(command.payload), i);
						break;
					case CommandKind::BindGeometry:
					{
						const BindGeometryCmd& c = std::get<BindGeometryCmd>(command.payload);
						st = bindGeometry(c, i);
						if (st.ok) boundGeometry = c.geometry;
						break;
					}
					case CommandKind::BindMaterial:
						st = bindMaterial(std::get<BindMaterialCmd>(command.payload), i);
						break;
					case CommandKind::BindConstants:
						st = bindConstants(std::get<BindConstantsCmd>(command.payload), i);
						break;
					case CommandKind::Draw:
						st = draw(std::get<DrawCmd>(command.payload), i);
						break;
					case CommandKind::Upload:
						st = upload(std::get<UploadCmd>(command.payload), i);
						break;
					case CommandKind::Resolve:
						st = resolve(std::get<ResolveCmd>(command.payload), i);
						break;
					case CommandKind::Composite:
						st = composite(std::get<CompositeCmd>(command.payload), i);
						break;
					case CommandKind::UiState:
						st = uiState(std::get<UiStateCmd>(command.payload), i);
						break;
					case CommandKind::Capture:
						st = capture(std::get<CaptureCmd>(command.payload), i);
						break;
					case CommandKind::Present:
						st = present(std::get<PresentCmd>(command.payload), i);
						break;
					default:
						st = fail(ErrorCode::InvalidCommand, i, "unknown command kind");
						break;
					}
					if (!st.ok)
					{
						rep.ok = false;
						return st;
					}
					++rep.commandsAccepted;
				}
				if (passOpen)
				{
					return fail(ErrorCode::PassUnclosed, count == 0 ? 0 : count - 1, "pass " + std::to_string(passId) + " was not ended");
				}
				if (presentSeen && presentIndex != count - 1)
				{
					return fail(ErrorCode::PresentNotLast, presentIndex, "Present must be the last command");
				}
				rep.ok = true;
				return Status::success();
			}
		};
	}

	Status validate(const Commands& commands, const RegistryView& registry, ValidationReport* report)
	{
		Validator validator(commands, registry);
		Status st = validator.run();
		if (report != nullptr) *report = validator.rep;
		return st;
	}

	// -----------------------------------------------------------------------
	// beginSubmission()
	// -----------------------------------------------------------------------

	Result<Submission> beginSubmission(const Commands& commands, ResourceRegistry& registry)
	{
		ValidationReport report;
		const RegistryView view = registry.view();
		const Status valid = validate(commands, view, &report);
		if (!valid.ok)
		{
			return Result<Submission>::failure(valid.code, valid.detail, valid.commandIndex);
		}

		// Collect upload targets, leases and writes from the validated list.
		std::vector<UploadRecord> uploads;
		std::vector<VersionLease> uploadVersions;
		std::vector<VersionLease> leases;
		std::vector<ResourceRef> writes;
		auto addWrite = [&writes](const ResourceRef& ref)
		{
			for (const ResourceRef& w : writes) if (w == ref) return;
			writes.push_back(ref);
		};
		for (const Command& command : commands.list)
		{
			switch (commandKindOf(command))
			{
			case CommandKind::BeginPass:
			{
				const BeginPassCmd& c = std::get<BeginPassCmd>(command.payload);
				for (const ResourceRef& a : c.colors) { addLease(leases, a.handle, a.version); addWrite(a); }
				if (c.depth.valid()) { addLease(leases, c.depth.handle, c.depth.version); addWrite(c.depth); }
				break;
			}
			case CommandKind::BindPipeline:
				addLease(leases, std::get<BindPipelineCmd>(command.payload).pipeline.handle, std::get<BindPipelineCmd>(command.payload).pipeline.version);
				break;
			case CommandKind::BindGeometry:
				addLease(leases, std::get<BindGeometryCmd>(command.payload).geometry.handle, std::get<BindGeometryCmd>(command.payload).geometry.version);
				break;
			case CommandKind::BindMaterial:
				addLease(leases, std::get<BindMaterialCmd>(command.payload).material.handle, std::get<BindMaterialCmd>(command.payload).material.version);
				break;
			case CommandKind::BindConstants:
				addLease(leases, std::get<BindConstantsCmd>(command.payload).buffer.handle, std::get<BindConstantsCmd>(command.payload).buffer.version);
				break;
			case CommandKind::Upload:
			{
				const UploadRecord& u = std::get<UploadRecord>(command.payload);
				uploads.push_back(u);
				addLease(leases, u.target.handle, u.target.version);
				if (!containsLease(uploadVersions, VersionLease{ u.target.handle, u.target.version }))
				{
					uploadVersions.push_back(VersionLease{ u.target.handle, u.target.version });
				}
				break;
			}
			case CommandKind::Resolve:
			{
				const ResolveCmd& c = std::get<ResolveCmd>(command.payload);
				addLease(leases, c.source.handle, c.source.version);
				addLease(leases, c.target.handle, c.target.version);
				addWrite(c.target);
				break;
			}
			case CommandKind::Composite:
			{
				const CompositeCmd& c = std::get<CompositeCmd>(command.payload);
				addLease(leases, c.source.handle, c.source.version);
				addLease(leases, c.target.handle, c.target.version);
				addWrite(c.target);
				break;
			}
			case CommandKind::Capture:
				addLease(leases, std::get<CaptureCmd>(command.payload).source.handle, std::get<CaptureCmd>(command.payload).source.version);
				break;
			default:
				break;
			}
		}

		PageTicket page{};
		const bool hasPage = !uploads.empty();
		Completion completion = 0;
		std::uint64_t uploadBytes = 0;
		for (const UploadRecord& u : uploads) uploadBytes += u.bytes;

		auto rollback = [&](std::size_t acquiredLeases, std::size_t startedUploads)
		{
			for (std::size_t i = acquiredLeases; i > 0; --i)
			{
				registry.releaseLease(leases[i - 1].handle, leases[i - 1].version);
			}
			for (std::size_t i = startedUploads; i > 0; --i)
			{
				registry.abortVersionUpload(uploadVersions[i - 1].handle, uploadVersions[i - 1].version);
			}
			if (hasPage && page.sequence != 0) registry.abortUploadPage(page);
		};

		// 1. Reserve the upload page first: the target versions are still
		//    PendingUpload at this point (acquireUploadPage validates that).
		//    completion == 0 lets the registry allocate the point only after
		//    the page checks pass, so a busy/oversized page leaves the registry
		//    (including its completion clock) untouched.
		if (hasPage)
		{
			Result<PageTicket> ticket = registry.acquireUploadPage(uploads, 0);
			if (!ticket.ok) return Result<Submission>::failure(ticket.code, ticket.detail);
			page = ticket.value;
			completion = page.completion;
		}
		else
		{
			completion = registry.allocateCompletion();
		}

		// 2. Move upload target versions PendingUpload -> Uploading.
		std::size_t startedUploads = 0;
		for (const VersionLease& v : uploadVersions)
		{
			const Status st = registry.beginVersionUpload(v.handle, v.version, completion);
			if (!st.ok)
			{
				rollback(0, startedUploads);
				return Result<Submission>::failure(st.code, st.detail);
			}
			++startedUploads;
		}

		// 3. Acquire one lease per referenced (handle, version).
		std::size_t acquiredLeases = 0;
		for (const VersionLease& l : leases)
		{
			const Status st = registry.acquireLease(l.handle, l.version);
			if (!st.ok)
			{
				rollback(acquiredLeases, startedUploads);
				return Result<Submission>::failure(st.code, st.detail);
			}
			++acquiredLeases;
		}

		// 4. Register the submission for signalCompletion().
		SubmissionRecord record;
		record.sequence = 0;
		record.completion = completion;
		record.hasPage = hasPage;
		record.page = hasPage ? page.page : 0;
		record.leases = leases;
		record.uploadVersions = uploadVersions;
		record.writes = writes;
		Result<std::uint64_t> registered = registry.registerSubmission(std::move(record));
		if (!registered.ok)
		{
			rollback(acquiredLeases, startedUploads);
			return Result<Submission>::failure(registered.code, registered.detail);
		}

		Submission submission;
		submission.sequence = registered.value;
		submission.hasPage = hasPage;
		submission.page = hasPage ? page.page : 0;
		submission.uploadBytes = uploadBytes;
		submission.uploads = std::move(uploads);
		submission.leases = std::move(leases);
		submission.completion = completion;
		return Result<Submission>::success(std::move(submission));
	}

	// -----------------------------------------------------------------------
	// encode()
	// -----------------------------------------------------------------------

	Result<Commands> encode(const GL_RUNTIME::PreparedFrame& frame, const EncodeBindings& bindings, const BackendCaps& caps)
	{
		if (frame.views.empty()) return Result<Commands>::failure(ErrorCode::InvalidCommand, "prepared frame has no views");
		if (caps.defaultWidth == 0 || caps.defaultHeight == 0)
		{
			return Result<Commands>::failure(ErrorCode::InvalidArgument, "backend default render size is zero");
		}
		if (caps.maxColorAttachments == 0)
		{
			return Result<Commands>::failure(ErrorCode::NotSupported, "backend accepts no color attachments");
		}
		if (!bindings.sceneColor.valid()) return Result<Commands>::failure(ErrorCode::InvalidCommand, "encode requires a scene color target");
		if (!bindings.pipeline.valid()) return Result<Commands>::failure(ErrorCode::InvalidCommand, "encode requires a pipeline binding");
		if (!bindings.material.valid()) return Result<Commands>::failure(ErrorCode::InvalidCommand, "encode requires a material binding");
		if (bindings.sceneDepth.valid() && !caps.supportsDepth)
		{
			return Result<Commands>::failure(ErrorCode::NotSupported, "backend does not support a depth attachment");
		}
		if (bindings.resolveTarget.valid())
		{
			if (!caps.supportsResolve) return Result<Commands>::failure(ErrorCode::NotSupported, "backend does not support resolve");
			if (caps.samples < 2) return Result<Commands>::failure(ErrorCode::NotSupported, "resolve requested without multisampling");
		}
		if (bindings.finalTarget.valid() && !caps.supportsComposite)
		{
			return Result<Commands>::failure(ErrorCode::NotSupported, "backend does not support composite");
		}
		if (bindings.ui && !caps.supportsUi) return Result<Commands>::failure(ErrorCode::NotSupported, "backend does not support UI state");
		if (bindings.ui && !bindings.finalTarget.valid())
		{
			return Result<Commands>::failure(ErrorCode::UiBeforeComposite, "UI requested without a composite target");
		}
		if (bindings.capture && !caps.supportsCapture) return Result<Commands>::failure(ErrorCode::NotSupported, "backend does not support capture");
		if (bindings.present && !caps.supportsPresent) return Result<Commands>::failure(ErrorCode::NotSupported, "backend does not support present");
		if (bindings.capture && frame.frameId == 0)
		{
			return Result<Commands>::failure(ErrorCode::InvalidCommand, "capture requires a nonzero frameId");
		}
		const bool useConstants = bindings.constants.valid() && bindings.constantsSize > 0;
		if (useConstants && bindings.constantsSize == 0)
		{
			return Result<Commands>::failure(ErrorCode::InvalidSlice, "constants slice is empty");
		}

		// Geometry lookup table: stable id -> binding index.
		struct GeometryLookup
		{
			const std::vector<EncodeBindings::GeometryBinding>* list;
			const EncodeBindings::GeometryBinding* find(Id stableId) const
			{
				for (const EncodeBindings::GeometryBinding& g : *list) if (g.stableId == stableId) return &g;
				return nullptr;
			}
		};
		const GeometryLookup lookup{ &bindings.geometries };
		auto checkBinding = [](const EncodeBindings::GeometryBinding* g, Id stableId, const char* what) -> Result<EncodeBindings::GeometryBinding>
		{
			if (g == nullptr)
			{
				return Result<EncodeBindings::GeometryBinding>::failure(ErrorCode::EncodeMissingGeometry, std::string(what) + " has no geometry binding for stable id " + std::to_string(stableId));
			}
			if (!g->geometry.valid())
			{
				return Result<EncodeBindings::GeometryBinding>::failure(ErrorCode::EncodeMissingGeometry, std::string(what) + " geometry binding for stable id " + std::to_string(stableId) + " has an empty geometry reference");
			}
			if (g->indexCount == 0)
			{
				return Result<EncodeBindings::GeometryBinding>::failure(ErrorCode::EncodeMissingGeometry, std::string(what) + " geometry binding for stable id " + std::to_string(stableId) + " has no indices");
			}
			return Result<EncodeBindings::GeometryBinding>::success(*g);
		};

		Commands out;
		out.frameId = frame.frameId;
		out.sceneEpoch = frame.sceneEpoch;
		out.frameDigest = frame.digest;

		const RectI fullRegion{ 0, 0, caps.defaultWidth, caps.defaultHeight };
		PassId nextPassId = 1;
		for (std::size_t viewIndex = 0; viewIndex < frame.views.size(); ++viewIndex)
		{
			const GL_RUNTIME::PreparedView& view = frame.views[viewIndex];
			if (view.viewId == 0) return Result<Commands>::failure(ErrorCode::InvalidCommand, "prepared view has viewId 0");

			BeginPassCmd begin;
			begin.pass = nextPassId++;
			begin.viewId = view.viewId;
			begin.viewport = Viewport{ 0, 0, caps.defaultWidth, caps.defaultHeight };
			begin.colors.push_back(bindings.sceneColor);
			if (caps.supportsDepth && bindings.sceneDepth.valid()) begin.depth = bindings.sceneDepth;
			if (viewIndex == 0) begin.clear = bindings.clear;
			out.list.emplace_back(begin);

			// Standard opaque + transparent draws (instanceCount 1).
			auto emitGeometry = [&out, &bindings, useConstants](const EncodeBindings::GeometryBinding& g)
			{
				DrawCmd d;
				d.indexType = g.indexType;
				d.indexOffset = g.indexOffset;
				d.indexCount = g.indexCount;
				d.instanceOffset = 0;
				d.instanceCount = 1;
				d.topology = PrimitiveTopology::TriangleList;
				out.list.emplace_back(d);
			};
			auto emitCommonBinds = [&out, &bindings, useConstants](const EncodeBindings::GeometryBinding& g)
			{
				out.list.emplace_back(BindPipelineCmd{ bindings.pipeline });
				out.list.emplace_back(BindMaterialCmd{ bindings.material });
				out.list.emplace_back(BindGeometryCmd{ g.geometry });
				if (useConstants)
				{
					BindConstantsCmd c;
					c.buffer = bindings.constants;
					c.slot = 0;
					c.offset = bindings.constantsOffset;
					c.size = bindings.constantsSize;
					out.list.emplace_back(c);
				}
			};

			for (Id stableId : view.opaqueIds)
			{
				Result<EncodeBindings::GeometryBinding> g = checkBinding(lookup.find(stableId), stableId, "opaque id");
				if (!g.ok) return Result<Commands>::failure(g.code, g.detail);
				emitCommonBinds(g.value);
				emitGeometry(g.value);
			}
			for (Id stableId : view.transparentIds)
			{
				Result<EncodeBindings::GeometryBinding> g = checkBinding(lookup.find(stableId), stableId, "transparent id");
				if (!g.ok) return Result<Commands>::failure(g.code, g.detail);
				emitCommonBinds(g.value);
				emitGeometry(g.value);
			}
			for (std::size_t extraIndex = 0; extraIndex < view.extraOpaqueIndices.size(); ++extraIndex)
			{
				if (bindings.extraGeometry.indexCount == 0 || !bindings.extraGeometry.geometry.valid()) continue; // extras not encodable -> skipped
				Result<EncodeBindings::GeometryBinding> g = checkBinding(&bindings.extraGeometry, 0, "extra");
				if (!g.ok) return Result<Commands>::failure(g.code, g.detail);
				emitCommonBinds(g.value);
				emitGeometry(g.value);
			}
			for (const GL_RUNTIME::PreparedInstanceBatch& batch : view.instanceBatches)
			{
				if (!batch.error.empty())
				{
					return Result<Commands>::failure(ErrorCode::InvalidCommand, "instance batch for stable id " + std::to_string(batch.proxyStableId) + " failed: " + batch.error);
				}
				if (batch.visibleStableIndices.size() != batch.visibleMatrices.size())
				{
					return Result<Commands>::failure(ErrorCode::InvalidCommand, "instance batch for stable id " + std::to_string(batch.proxyStableId) + " has mismatched index/matrix counts");
				}
				if (batch.visibleStableIndices.empty()) continue; // 0 visible instances -> no draw
				Result<EncodeBindings::GeometryBinding> g = checkBinding(lookup.find(static_cast<Id>(batch.proxyStableId)), static_cast<Id>(batch.proxyStableId), "instanced proxy");
				if (!g.ok) return Result<Commands>::failure(g.code, g.detail);
				emitCommonBinds(g.value);
				// Consecutive equal stable ids collapse into one instanced draw.
				std::size_t i = 0;
				while (i < batch.visibleStableIndices.size())
				{
					std::size_t j = i + 1;
					while (j < batch.visibleStableIndices.size() && batch.visibleStableIndices[j] == batch.visibleStableIndices[i]) ++j;
					DrawCmd d;
					d.indexType = g.value.indexType;
					d.indexOffset = g.value.indexOffset;
					d.indexCount = g.value.indexCount;
					d.instanceOffset = i;
					d.instanceCount = j - i;
					d.topology = PrimitiveTopology::TriangleList;
					out.list.emplace_back(d);
					i = j;
				}
			}
			out.list.emplace_back(EndPassCmd{ begin.pass });
		}

		if (bindings.resolveTarget.valid())
		{
			ResolveCmd r;
			r.source = bindings.sceneColor;
			r.target = bindings.resolveTarget;
			r.samples = caps.samples;
			r.region = fullRegion;
			out.list.emplace_back(r);
		}
		if (bindings.finalTarget.valid())
		{
			CompositeCmd c;
			c.source = bindings.resolveTarget.valid() ? bindings.resolveTarget : bindings.sceneColor;
			c.target = bindings.finalTarget;
			c.samples = 1;
			c.region = fullRegion;
			out.list.emplace_back(c);
		}
		if (bindings.ui)
		{
			UiStateCmd u;
			u.viewId = frame.views.front().viewId;
			u.visible = true;
			u.region = fullRegion;
			out.list.emplace_back(u);
		}
		if (bindings.capture)
		{
			CaptureCmd c;
			c.frameId = frame.frameId;
			c.source = bindings.sceneColor;
			c.stage = CaptureStage::SceneColor;
			c.region = fullRegion;
			out.list.emplace_back(c);
		}
		if (bindings.present)
		{
			PresentCmd p;
			p.viewId = frame.views.front().viewId;
			out.list.emplace_back(p);
		}
		return Result<Commands>::success(std::move(out));
	}
}
