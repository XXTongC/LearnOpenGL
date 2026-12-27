#pragma once
#include "GlOwnerGate.h"
#include "../ResourceRegistry.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <stdexcept>
#include <stop_token>
#include <thread>

namespace GL_RHI
{
	// One presenting context. Install before handoff, remove after join.
	// Only the owner executing a frame has an active page. Static uploads
	// and synchronous resource preparation outside draw keep the GL path.
	class GlUploadPages
	{
		struct Page { GLuint buffer{}; GLsync fence{}; };
		std::array<Page, ResourceRegistry::kUploadPageCount> pages{};
		inline static thread_local GlUploadPages* active{};
		inline static PFNGLBUFFERDATAPROC data{};
		inline static PFNGLBUFFERSUBDATAPROC sub{};
		Page* page{};
		size_t cursor{};
		GLint previous{};
		size_t used{};
		bool overflow{};

		static bool ready(Page& p, GLuint64 timeout)
		{
			if (!p.fence) return true;
			const auto status = glClientWaitSync(p.fence, timeout ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, timeout);
			if (status == GL_WAIT_FAILED) throw std::runtime_error("upload fence failed");
			if (status == GL_TIMEOUT_EXPIRED) return false;
			glDeleteSync(p.fence);
			p.fence = nullptr;
			return true;
		}

		// Called inside the noexcept GL gate. On a late packet error suppress
		// the offending copy and fail the frame before readback or swap.
		void copy(GLenum target, GLintptr offset, GLsizeiptr bytes, const void* src) noexcept
		{
			if (overflow || bytes < 0 || size_t(bytes) > capacity - used)
			{
				overflow = true;
				return;
			}
			sub(GL_COPY_READ_BUFFER, used, bytes, src);
			GateInvoke<decltype(glad_glCopyBufferSubData)>::call("glCopyBufferSubData",
				glad_glCopyBufferSubData, GL_COPY_READ_BUFFER, target, used, offset, bytes);
			used += size_t(bytes);
			peak = (std::max)(peak, used);
		}
		static void APIENTRY streamData(GLenum target, GLsizeiptr bytes, const void* src, GLenum hint)
		{
			if (!active || !src || !bytes || (hint != GL_STREAM_DRAW && hint != GL_DYNAMIC_DRAW))
				return data(target, bytes, src, hint);
			if (bytes < 0 || size_t(bytes) > capacity - active->used) { active->overflow = true; return; }
			data(target, bytes, nullptr, hint);
			active->copy(target, 0, bytes, src);
		}
		static void APIENTRY streamSub(GLenum target, GLintptr offset, GLsizeiptr bytes, const void* src)
		{
			if (!active || !src || !bytes) return sub(target, offset, bytes, src);
			active->copy(target, offset, bytes, src);
		}
		void begin(bool hold, bool timeout, std::stop_token stop)
		{
			page = nullptr;
			for (size_t i = 0; i < pages.size(); ++i)
			{
				auto& p = pages[(cursor + i) % pages.size()];
				if (!p.buffer) { if (!page) page = &p; continue; }
				if (!p.fence || (!hold && !timeout && ready(p, 0))) { page = &p; break; }
			}
			if (!page)
			{
				++waits;
				const auto start = std::chrono::steady_clock::now();
				while (timeout || !ready(pages[cursor], 1'000'000))
				{
					if (timeout) std::this_thread::sleep_for(std::chrono::milliseconds(1));
					if (stop.stop_requested() || std::chrono::steady_clock::now() - start > std::chrono::seconds(1))
					{
						waitNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
						throw std::runtime_error("PageWait stopped or timed out");
					}
				}
				waitNs += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
				page = &pages[cursor];
			}
			cursor = (size_t(page - pages.data()) + 1) % pages.size();
			glGetIntegerv(GL_COPY_READ_BUFFER_BINDING, &previous);
			if (!page->buffer)
			{
				glGenBuffers(1, &page->buffer);
				glBindBuffer(GL_COPY_READ_BUFFER, page->buffer);
				data(GL_COPY_READ_BUFFER, capacity, nullptr, GL_STREAM_DRAW);
				GLint actual{};
				glGetBufferParameteriv(GL_COPY_READ_BUFFER, GL_BUFFER_SIZE, &actual);
				if (!page->buffer || actual != capacity)
				{
					glBindBuffer(GL_COPY_READ_BUFFER, previous);
					throw std::runtime_error("upload storage unavailable");
				}
				pagesPeak = (std::max)(pagesPeak, ++live);
			}
			else glBindBuffer(GL_COPY_READ_BUFFER, page->buffer);
			used = 0;
			overflow = false;
			active = this;
		}
		void end() noexcept
		{
			active = nullptr;
			glBindBuffer(GL_COPY_READ_BUFFER, previous);
			page->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		}
	public:
		static constexpr size_t capacity = ResourceRegistry::kUploadPageBytes;
		size_t peak{}, live{}, pagesPeak{}, waits{}, retiring{}, retiringPeak{};
		long long waitNs{};
		void install()
		{
			data = glad_glBufferData;
			sub = glad_glBufferSubData;
			glad_glBufferData = streamData;
			glad_glBufferSubData = streamSub;
		}
		void uninstall()
		{
			glad_glBufferData = data;
			glad_glBufferSubData = sub;
		}
		struct Frame
		{
			GlUploadPages& pool;
			Frame(GlUploadPages& pages, bool hold, bool timeout, std::stop_token stop) : pool(pages) { pool.begin(hold, timeout, stop); }
			Frame(const Frame&) = delete;
			~Frame() { if (active) pool.end(); }
			void finish()
			{
				pool.end();
				if (!pool.page->fence || pool.overflow) throw std::runtime_error("upload page overflow or fence failure");
			}
		};
		void reset() noexcept
		{
			// Do not create a new generation over outstanding transfers.
			// Deletion on a broken timeline is deferred by GL. Keep the
			// unresolved count visible and prevent another epoch.
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			for (const auto& p : pages) if (p.fence) ++retiring;
			retiringPeak = (std::max)(retiringPeak, retiring);
			for (auto& p : pages)
			{
				if (p.fence)
				{
					while (std::chrono::steady_clock::now() < deadline)
					{
						const auto status = glClientWaitSync(p.fence, GL_SYNC_FLUSH_COMMANDS_BIT, 1'000'000);
						if (status == GL_TIMEOUT_EXPIRED) continue;
						if (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED) --retiring;
						break;
					}
					glDeleteSync(p.fence);
				}
				if (p.buffer) glDeleteBuffers(1, &p.buffer);
				p = {};
			}
			live = 0;
		}
	};
}
