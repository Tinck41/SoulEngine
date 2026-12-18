#pragma once

#include "SDL3/SDL_gpu.h"

#include <cstddef>
#include <functional>

namespace se {
	// Formats of a view's render targets: part of the pipeline cache key, since SDL GPU (like Metal,
	// Vulkan and D3D12) bakes target formats and sample count into a graphics pipeline.
	// Set by whoever sets the view's textures: SDL cannot query a texture's format.
	struct RenderTargetFormat {
		SDL_GPUTextureFormat color = SDL_GPU_TEXTUREFORMAT_INVALID; // INVALID: no color target
		SDL_GPUTextureFormat depth = SDL_GPU_TEXTUREFORMAT_INVALID; // INVALID: no depth target
		SDL_GPUSampleCount samples = SDL_GPU_SAMPLECOUNT_1;

		bool has_color() const { return color != SDL_GPU_TEXTUREFORMAT_INVALID; }
		bool has_depth() const { return depth != SDL_GPU_TEXTUREFORMAT_INVALID; }

		bool operator==(const RenderTargetFormat&) const = default;
	};

	struct RenderTargetFormatHash {
		std::size_t operator()(const RenderTargetFormat& format) const {
			const auto packed = (static_cast<std::size_t>(format.color) << 32)
				^ (static_cast<std::size_t>(format.depth) << 8)
				^ static_cast<std::size_t>(format.samples);

			return std::hash<std::size_t>{}(packed);
		}
	};
}
