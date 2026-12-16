#pragma once

#include "SDL3/SDL_gpu.h"
#include "SDL3/SDL_log.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace se {
	class IGPUBuffer {
	public:
		virtual ~IGPUBuffer() = default;
		virtual bool upload(SDL_GPUCopyPass* copy_pass) = 0;
		virtual void clear() = 0;
		virtual size_t pending_size() const = 0;
		virtual SDL_GPUBuffer* sdl_buffer() const = 0;
	};

	// Growable GPU buffer of T elements with deferred upload.
	//
	// push_back/append only queue requests on the CPU (pending); nothing goes to the GPU yet.
	// upload(copy_pass) commits everything queued in one batch: grows the GPU buffer if needed,
	// writes the data into the transfer buffer and records a single copy command.
	//
	// - size() is what is already committed to the GPU buffer, pending_size() is what waits for upload().
	// - push_back/append return the index the element will have after upload():
	//   it can be used right away as an instance index etc.
	// - The sdl_buffer() handle may change on upload() (growth): fetch it after the upload.
	// - T must match the shader struct layout (alignment/padding).
	template<typename T>
	class GPUBuffer final : public IGPUBuffer {
		static_assert(std::is_trivially_copyable_v<T>, "GPUBuffer<T>: T must be trivially copyable");

	public:
		static constexpr size_t default_capacity = 64;

		GPUBuffer() = default;

		// info.size sets the initial capacity in bytes (rounded down to whole T);
		// if it is less than sizeof(T), default_capacity elements are used.
		static GPUBuffer create(SDL_GPUDevice* device, const SDL_GPUBufferCreateInfo& info) {
			return GPUBuffer(device, info);
		}

		GPUBuffer(const GPUBuffer&) = delete;
		GPUBuffer& operator=(const GPUBuffer&) = delete;

		GPUBuffer(GPUBuffer&& other) noexcept {
			swap(other);
		}

		GPUBuffer& operator=(GPUBuffer&& other) noexcept {
			if (this != &other) {
				release();
				swap(other);
			}

			return *this;
		}

		~GPUBuffer() {
			release();
		}

		// Queues one element. Returns its future index.
		size_t push_back(const T& data) {
			const size_t index = count_ + pending.size();

			pending.push_back(data);

			return index;
		}

		// Queues a batch. Returns the future index of its first element.
		size_t append(std::span<const T> data) {
			const size_t index = count_ + pending.size();

			pending.insert(pending.end(), data.begin(), data.end());

			return index;
		}

		// Preallocates the pending storage (so push_back does not allocate during the frame).
		void reserve_pending(size_t count) {
			pending.reserve(count);
		}

		// Commits all queued requests with a single copy command.
		// On failure pending is kept, so the call can be retried.
		bool upload(SDL_GPUCopyPass* copy_pass) override {
			if (pending.empty()) {
				return true;
			}

			if (!buffer) {
				return false;
			}

			const size_t required = count_ + pending.size();

			if (required > capacity_) {
				size_t new_capacity = capacity_;

				while (new_capacity < required) {
					new_capacity *= 2;
				}

				if (!resize(copy_pass, new_capacity)) {
					return false;
				}
			}

			const auto bytes = static_cast<Uint32>(pending.size() * sizeof(T));

			if (!ensure_transfer_capacity(bytes)) {
				return false;
			}

			// cycle = true: if the transfer buffer is already used by a command in the same
			// command buffer, SDL hands out a fresh backing allocation, so earlier data is not overwritten.
			void* mapped = SDL_MapGPUTransferBuffer(device, transfer_buffer, true);

			if (!mapped) {
				SDL_LogError(SDL_LOG_CATEGORY_GPU, "GPUBuffer: map failed: %s", SDL_GetError());

				return false;
			}

			std::memcpy(mapped, pending.data(), bytes);

			SDL_UnmapGPUTransferBuffer(device, transfer_buffer);

			const SDL_GPUTransferBufferLocation source{
				.transfer_buffer = transfer_buffer,
				.offset = 0,
			};
			const SDL_GPUBufferRegion destination{
				.buffer = buffer,
				.offset = static_cast<Uint32>(count_ * sizeof(T)),
				.size = bytes,
			};

			// cycle must be false: true would discard the elements already written.
			SDL_UploadToGPUBuffer(copy_pass, &source, &destination, false);

			count_ = required;

			pending.clear();   // keeps the vector capacity

			return true;
		}

		// Grow only. The contents [0, size()) are copied to the same offsets,
		// so indices handed out earlier stay valid.
		// Normally called from upload(), but can be called manually (e.g. to reserve at startup).
		bool resize(SDL_GPUCopyPass* copy_pass, size_t new_capacity) {
			if (new_capacity <= capacity_) {
				return true;
			}

			auto new_info = buffer_info;
			new_info.size = static_cast<Uint32>(new_capacity * sizeof(T));

			auto* new_buffer = SDL_CreateGPUBuffer(device, &new_info);

			if (!new_buffer) {
				SDL_LogError(SDL_LOG_CATEGORY_GPU, "GPUBuffer: create failed: %s", SDL_GetError());

				return false;
			}

			if (count_ > 0) {
				const SDL_GPUBufferLocation source{ .buffer = buffer, .offset = 0 };
				const SDL_GPUBufferLocation destination{ .buffer = new_buffer, .offset = 0 };

				SDL_CopyGPUBufferToBuffer(copy_pass, &source, &destination,
					static_cast<Uint32>(count_ * sizeof(T)), false);
			}

			// SDL releases the resource once it is safe (after the commands using it complete).
			SDL_ReleaseGPUBuffer(device, buffer);

			buffer = new_buffer;
			buffer_info = new_info;
			capacity_ = new_capacity;

			return true;
		}

		// Resets both committed and pending data (for data rewritten every frame).
		// GPU memory is kept.
		void clear() override {
			count_ = 0;
			pending.clear();
		}

		SDL_GPUBuffer* sdl_buffer() const override { return buffer; }

		bool valid() const { return buffer != nullptr; }
		bool empty() const { return count_ == 0 && pending.empty(); }

		size_t size() const { return count_; }                                  // already on the GPU
		size_t pending_size() const override { return pending.size(); }         // waits for upload()
		size_t total_size() const { return count_ + pending.size(); }           // after upload()
		size_t capacity() const { return capacity_; }
		size_t size_bytes() const { return count_ * sizeof(T); }

	private:
		GPUBuffer(SDL_GPUDevice* device, const SDL_GPUBufferCreateInfo& info) :
			device(device),
			buffer_info(info)
		{
			capacity_ = info.size >= sizeof(T) ? info.size / sizeof(T) : default_capacity;
			buffer_info.size = static_cast<Uint32>(capacity_ * sizeof(T));

			buffer = SDL_CreateGPUBuffer(device, &buffer_info);

			if (!buffer) {
				SDL_LogError(SDL_LOG_CATEGORY_GPU, "GPUBuffer: create failed: %s", SDL_GetError());
			}
		}

		// The transfer buffer is created lazily and grows to the largest batch,
		// not to the size of the whole GPU buffer.
		bool ensure_transfer_capacity(Uint32 bytes) {
			if (transfer_buffer && transfer_capacity >= bytes) {
				return true;
			}

			const auto new_size = std::max<Uint32>(bytes, transfer_capacity * 2);

			const SDL_GPUTransferBufferCreateInfo info{
				.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
				.size = new_size,
			};

			auto* new_transfer = SDL_CreateGPUTransferBuffer(device, &info);

			if (!new_transfer) {
				SDL_LogError(SDL_LOG_CATEGORY_GPU, "GPUBuffer: transfer create failed: %s", SDL_GetError());

				return false;
			}

			if (transfer_buffer) {
				SDL_ReleaseGPUTransferBuffer(device, transfer_buffer);
			}

			transfer_buffer = new_transfer;
			transfer_capacity = new_size;

			return true;
		}

		void release() {
			if (device) {
				if (buffer) {
					SDL_ReleaseGPUBuffer(device, buffer);
				}

				if (transfer_buffer) {
					SDL_ReleaseGPUTransferBuffer(device, transfer_buffer);
				}
			}

			buffer = nullptr;
			transfer_buffer = nullptr;
			transfer_capacity = 0;
			count_ = 0;
			capacity_ = 0;

			pending.clear();
		}

		void swap(GPUBuffer& other) noexcept {
			std::swap(device, other.device);
			std::swap(buffer, other.buffer);
			std::swap(transfer_buffer, other.transfer_buffer);
			std::swap(buffer_info, other.buffer_info);
			std::swap(transfer_capacity, other.transfer_capacity);
			std::swap(count_, other.count_);
			std::swap(capacity_, other.capacity_);
			std::swap(pending, other.pending);
		}

		SDL_GPUDevice* device = nullptr;

		SDL_GPUBuffer* buffer = nullptr;
		SDL_GPUTransferBuffer* transfer_buffer = nullptr;

		SDL_GPUBufferCreateInfo buffer_info{};

		std::vector<T> pending;

		Uint32 transfer_capacity = 0;

		size_t count_ = 0;
		size_t capacity_ = 0;
	};
}
