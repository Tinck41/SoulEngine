#pragma once

#include "ecsModule/render_module/light_uniform.h"
#include "ecsModule/render_module/material.h"
#include "ecsModule/render_module/render_phase.h"
#include "ecsModule/render_module/render_target_format.h"
#include "flecs.h"
#include "SDL3/SDL.h"
#include "rect.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <typeindex>
#include <vector>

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

	struct RenderTargetTexture {};

	struct ExtractedRenderTarget {

	};

	// Empty rect (zero size): the render loop keeps the full target as the viewport.
	struct Viewport {
		RectF rect{}; // value-init: Flecs does not value-initialize components and glm would leave garbage

		float min_depth = 0.f;
		float max_depth = 1.f;
	};

	// Views of one pass that share their targets (target_texture, depth_texture, layer) are drawn in
	// one render pass, each with its own viewport: the first of them applies its load ops, so e.g.
	// all shadow atlas tiles are cleared once. Views are drawn in (order, targets, id) order.
	struct RenderView {
		glm::mat4 view_proj{ 1.f };

		Viewport viewport;

		SDL_GPUTexture* target_texture = nullptr;
		SDL_GPUTexture* depth_texture = nullptr;

		Color clear_color = BLACK;

		SDL_GPULoadOp load_op = SDL_GPU_LOADOP_CLEAR;
		SDL_GPUStoreOp depth_store_op = SDL_GPU_STOREOP_DONT_CARE;

		int32_t order = 0;
		uint8_t layer = 0; // layer of an array or cube target

		// formats of target_texture / depth_texture: selects the pipeline variant from RenderPipelineCache
		RenderTargetFormat format;
	};

	struct ViewOf {};
	struct BoundTo {};

	// Blinn-Phong surface. Usually set on a prefab and inherited by its instances. The maps are
	// loaded from their paths when the material is set (once on the prefab, not per instance);
	// an empty path leaves the map empty (the render loop binds the white fallback).
	struct PhongMaterial {
		float shininess = 32.f;

		std::string diffuse_map_path;
		std::string specular_map_path;
		std::string normal_map_path;

		std::shared_ptr<Texture> diffuse_map;
		std::shared_ptr<Texture> specular_map;
		std::shared_ptr<Texture> normal_map;
	};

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

		// shadow cube projection range (used only with CastShadows)
		float shadow_near = 0.1f;
		float shadow_far  = 25.f;
	};

	struct SpotLight {
		glm::vec3 direction;

		Color ambient;
		Color diffuse;
		Color specular;

		float cut_off_angle;       // degrees
		float outer_cut_off_angle; // degrees

		float linear;
		float constant;
		float quadratic;

		// shadow projection range (used only with CastShadows)
		float shadow_near = 0.1f;
		float shadow_far  = 25.f;
	};

	// Depth format of all shadow maps: the mesh shadow pipeline is shared by every shadow view.
	inline constexpr SDL_GPUTextureFormat SHADOW_DEPTH_FORMAT = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

	// The light casts shadows. Point and spot lights take tiles of the ShadowAtlas (6 for a point
	// light, one per cube face; 1 for a spot light) and get one child shadow view (ShadowFace) per tile.
	struct CastShadows {};

	// Child shadow view of a point or spot light: renders into one atlas tile.
	struct ShadowFace {
		uint8_t face = 0; // point light: +X, -X, +Y, -Y, +Z, -Z; spot light: 0
	};

	// Atlas tiles of a shadow casting light (set on the light), one per ShadowFace.
	struct ShadowAllocation {
		std::array<uint32_t, 6> tiles{};
		uint8_t count = 0;
	};

	// Shadow atlas of point and spot lights: one 2D depth texture split into square tiles.
	// Every shadow view renders into its tile with a viewport and is sampled by reprojecting with
	// the same view_proj (point lights pick the face by the major axis), so cube face orientation
	// conventions never matter. Registered in GlobalRenderTexture under ShadowAtlasMap.
	struct ShadowAtlas {
		SDL_GPUTexture* texture = nullptr;

		uint32_t size      = 4096;
		uint32_t tile_size = 512;

		std::vector<uint32_t> free_tiles;

		uint32_t tiles_per_row() const { return size / tile_size; }
		uint32_t tile_count() const { return tiles_per_row() * tiles_per_row(); }

		RectF tile_rect(uint32_t tile) const {
			const auto x = static_cast<float>((tile % tiles_per_row()) * tile_size);
			const auto y = static_cast<float>((tile / tiles_per_row()) * tile_size);

			return RectF::from_xy_wh(x, y, static_cast<float>(tile_size), static_cast<float>(tile_size));
		}

		// tile rect in atlas uv: xy origin, zw size
		glm::vec4 uv_rect(uint32_t tile) const {
			const auto rect = tile_rect(tile);
			const auto inv  = 1.f / static_cast<float>(size);

			return { rect.min.x * inv, rect.min.y * inv, rect.get_width() * inv, rect.get_height() * inv };
		}
	};

	// Tag of the shadow atlas texture in the GlobalRenderTexture registry.
	struct ShadowAtlasMap {};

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
	struct ToneMappingPass {};

	struct ToneMappingRenderer {
		flecs::entity_t shader_entity;
	};

	struct HDR {
		bool enabled = true;
		float exposure;
	};

	struct HdrUniform {
		bool enabled = true;
		float exposure;
	};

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
