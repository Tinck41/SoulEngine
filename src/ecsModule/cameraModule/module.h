#pragma once

#include "color.h"
#include "dag.h"
#include "flecs.h"
#include "rect.h"
#include "vec2.hpp"
#include "mat4x4.hpp"
#include "texture.h"

#include <unordered_set>
#include <variant>
#include <memory>

namespace se {
	using CameraCompositionGraph = Dag<flecs::entity>;

	struct Camera {
		struct Auto {};
		struct Empty {};

		float fov = 60.f;

		RectF viewport;

		// Flecs constructs components as `new (ptr) T` (no value-init), and without GLM_FORCE_CTOR_INIT
		// glm leaves vectors and matrices uninitialized, so the defaults are explicit.
		glm::vec3 look_at{ 0.f };
		glm::vec2 offset{ 0.f };

		float near_plane = 1.f;
		float far_plane = 1000.f;

		glm::mat4 view{ 1.f };       // Camera3d: lookAt(position, look_at)
		glm::mat4 projection{ 1.f }; // screen ortho projection (2D and UI)

		std::variant<Auto, Empty, flecs::entity_t, std::shared_ptr<Texture>> render_target = Auto{};

		Color clear_color = TRANSPARENT;

		bool skip_visible_check = false;
		bool has_color_target = false;
	};

	struct RenderTarget {
		struct WindowEntity {
			flecs::entity_t entity;
		};

		struct TextureEntity {
			flecs::entity_t entity;
		};

		struct Texture {
			std::shared_ptr<se::Texture> ptr;
		};
	};

	struct RenderTexture {
		SDL_GPUTexture* texture = nullptr;
	};

	struct Camera3d {
		SDL_GPUTexture* depth_texture = nullptr;
	};

	struct Camera2d {};

	struct WindowResize {
		flecs::entity_t window_entity;

		int width;
		int height;
	};

	struct Visible2d {
		bool value = false;
	};

	struct VisibleEntities {
		std::unordered_set<flecs::entity_t> entities;
	};

	struct Aabb {
		glm::vec2 min;
		glm::vec2 max;

		bool is_intersect(const Aabb& other) const {
			if (other.min == other.max) {
				return false;
			}

			return 
				other.max.x > min.x &&
				other.min.x < max.x &&
				other.max.y > min.y &&
				other.min.y < max.y;
		}
	};

	struct RenderLayers {
		std::uint32_t mask = 1u << 1;

		static std::uint32_t layer(std::uint32_t layer) {
			return 1u << layer;
		};

		RenderLayers operator|(const RenderLayers& other) const {
			return { mask | other.mask };
		}

		bool intersects(const RenderLayers& other) const {
			return (mask & other.mask) != 0;
		}

		constexpr static std::uint32_t DEFAULT = 1u << 1;
		constexpr static std::uint32_t UI = 1u << 2;
	};

	struct CameraModule {
		CameraModule(flecs::world& world);
	};
}
