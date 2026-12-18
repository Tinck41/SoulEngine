#pragma once

#include "SDL3/SDL.h"
#include "ext/vector_int2.hpp"
#include "flecs.h"

#include <cstdint>
#include <string>

namespace se {
	struct Window {
		enum class WindowState : std::uint8_t {
			Hidden,
			Present,
		};

		// Bitmask (flecs::bitmask): in scripts `flags: Resizable` or `flags: Fullscreen|Resizable`.
		struct WindowFlags : flecs::bitmask {
			static constexpr std::uint32_t None       = 0;
			static constexpr std::uint32_t Fullscreen = 1u << 0;
			static constexpr std::uint32_t Resizable  = 1u << 1;
		};

		int width = 0;
		int height = 0;
		std::uint32_t flags = WindowFlags::None;

		bool has_focus = true;

		// Flecs does not value-initialize components: without defaults these hold garbage
		SDL_Window* handle = nullptr;
		SDL_GPUTexture* swapchain_texture = nullptr;
		SDL_GPUTextureFormat swapchain_format = SDL_GPU_TEXTUREFORMAT_INVALID; // set by render_module with the texture

		std::uint32_t window_id = 0;

		WindowState state = WindowState::Present;

		std::string title = "Soul Engine";
	};

	struct MainWindow {};
	struct FreshWindow {};
}
