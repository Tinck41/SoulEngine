#pragma once

#include "ecsModule/render_module/light_uniform.h"
#include "ecsModule/render_module/material.h"
#include "ecsModule/render_module/render_phase.h"
#include "flecs.h"
#include "SDL3/SDL.h"
#include "rect.h"

#include <memory>
#include <typeindex>
#include <cassert>

namespace se {
	struct RenderStats {
		int draw_calls = 0;
	};

	template<typename T>
	struct ExtractedRenderData {
		std::vector<T> data;
	};

	// Per-frame draw candidates from all modules: RenderItem with shader_entity but without
	// pipeline_entity/layout_entity and phase. Cleared in PostUpdate, filled in CollectRenderData,
	// distributed to views in SortRenderData.
	struct RenderCandidates {
		std::vector<RenderItem> items;
	};

	// Global GPU buffer (one per frame, shared by all views): geometry, lights, quad indices...
	// Stored as the pair (GlobalRenderBuffer, Tag) on the GlobalRenderBuffer component entity and owns the buffer.
	// Layout slots (Source::Global, vertex_buffers, index_id) refer to it by tag id.
	// render_module uploads it (a system in PrepareRenderData): modules only append data.
	//
	// Creation: create_global_buffer<T>(world, world.id<Tag>(), device, usage) on module import.
	// Access:   global_buffer<T>(world, world.id<Tag>()).
	// The buffer object lives in a unique_ptr, so a GPUBuffer<T>& stays valid even when the
	// registry entity moves to another table; never keep a reference to the component itself.
	struct GlobalRenderBuffer {
		std::unique_ptr<IGPUBuffer> buffer;
		std::type_index type = typeid(void);

		GlobalRenderBuffer() = default;
		GlobalRenderBuffer(GlobalRenderBuffer&&) noexcept = default;
		GlobalRenderBuffer& operator=(GlobalRenderBuffer&&) noexcept = default;
		GlobalRenderBuffer(const GlobalRenderBuffer&) = delete;
		GlobalRenderBuffer& operator=(const GlobalRenderBuffer&) = delete;
	};

	// Structural change: call on module import (or from an observer), not from a system (the world is readonly there).
	template<typename T>
	GPUBuffer<T>& create_global_buffer(const flecs::world& world, flecs::id_t tag, SDL_GPUDevice* device, SDL_GPUBufferUsageFlags usage) {
		auto buffer = std::make_unique<GPUBuffer<T>>(GPUBuffer<T>::create(device, SDL_GPUBufferCreateInfo{ .usage = usage }));
		auto& result = *buffer;

		auto& entry = world.ensure<GlobalRenderBuffer>(tag);

		assert(!entry.buffer && "global buffer with this tag already exists");

		entry.buffer = std::move(buffer);
		entry.type = typeid(T);

		return result;
	}

	// Data access: fine from systems (not a structural change).
	template<typename T>
	GPUBuffer<T>& global_buffer(const flecs::world& world, flecs::id_t tag) {
		auto& entry = world.get_mut<GlobalRenderBuffer>(tag);

		assert(entry.buffer && entry.type == std::type_index(typeid(T)) && "global buffer missing or of another type");

		return static_cast<GPUBuffer<T>&>(*entry.buffer);
	}

	// Global texture registry: world.set<GlobalRenderTexture, Tag>({ texture }).
	// Texture slots with Source::Global refer to an entry by tag id.
	// The handle is stable until the texture is recreated; its owner updates the entry itself.
	struct GlobalRenderTexture {
		SDL_GPUTexture* texture = nullptr;

		// Optional owner: keeps the texture alive and exposes its size. Empty when the texture
		// is owned elsewhere (e.g. the shadow map belongs to the light's RenderView).
		std::shared_ptr<Texture> owner;
	};

	// Directional light shadow map (depth of the shadow view).
	struct ShadowMap {};

	// 1x1 white texture: fallback for empty texture slots and the default sprite texture.
	struct WhiteTexture {};

	struct Viewport {
		RectF rect;

		float min_depth = 0.f;
		float max_depth = 1.f;
	};

	struct RenderView {
		glm::mat4 view_proj;

		Viewport viewport;

		SDL_GPUTexture* target_texture = nullptr;
		SDL_GPUTexture* depth_texture = nullptr;

		Color clear_color = BLACK;

		SDL_GPULoadOp load_op = SDL_GPU_LOADOP_CLEAR;
		SDL_GPUStoreOp depth_store_op = SDL_GPU_STOREOP_DONT_CARE;

		int32_t order = 0;
	};

	struct ViewOf {};
	struct BoundTo {};

	struct DirLight {
		glm::vec3 direction;

		Color ambient;
		Color diffuse;
		Color specular;
	};

	struct PointLight {
		Color ambient;
		Color diffuse;
		Color specular;

		float linear;
		float constant;
		float quadratic;
	};

	struct SpotLight {
		glm::vec3 direction;

		Color ambient;
		Color diffuse;
		Color specular;

		float cut_off_angle;
		float outer_cut_off_angle;

		float linear;
		float constant;
		float quadratic;
	};

	struct Skybox {};
	struct Opaque3d {};
	struct Transparent3d {};
	struct Opaque2d {};
	struct Transparent2d {};
	// UI on top of the scene: layering order by sort_value (PhaseSort::Ascending)
	struct TransparentUi {};

	struct RenderDevice {
		SDL_GPUDevice* gpu;
	};

	struct RenderFrameState {
		SDL_GPUCommandBuffer* command_buffer = nullptr;
	};

	// Pass entity tag (MainPass and ShadowPass add it via With)
	struct RenderPass {};

	struct ShadowPass {};
	struct MainPass {};

	struct RenderPasses { 
		std::vector<flecs::entity> order;
	};

	struct RenderModule {
		RenderModule(flecs::world& world);
	};

	struct ClipContent : public RectI {
		ClipContent(int x, int y, int w, int h) : RectI{ .min = glm::vec2(x, y), .max = glm::vec2(x + w, y + h) } {}
		ClipContent(RectI rect) : RectI(rect) {}

		operator RectF() const {
			return {
				.min = min,
				.max = max,
			};
		}

		ClipContent() = default;
	};

}
