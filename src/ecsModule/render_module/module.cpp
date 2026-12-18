#include "module.h"

#include "ecsModule/mesh3d_module/components.h"
#include "render_data_extractor.h"
#include "debug/profiler.h"
#include "ecsModule/cameraModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/default_uniform.h"
#include "ecsModule/render_module/light_uniform.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/windowModule/components.h"
#include "ecsModule/windowModule/module.h"
#include "ext/matrix_clip_space.hpp"
#include "ext/matrix_transform.hpp"
#include "render_phase.h"
#include "material.h"
#include "spdlog/spdlog.h"
#include "utils/sdl.h"
#include "utils/visit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <unordered_set>

using namespace se;

struct ViewRef {
	flecs::entity entity;

	const RenderView* view;
};

LayoutBuffers make_layout_buffers(flecs::world& world, const RenderBufferLayout& layout, SDL_GPUDevice* gpu) {
	LayoutBuffers result;

	auto fill = [&](const std::vector<RenderBufferSlot>& slots, SDL_GPUBufferUsageFlags usage, std::vector<std::unique_ptr<IGPUBuffer>>& out) {
		for (const auto& slot : slots) {
			if (slot.source != RenderBufferSlot::Source::Local) {
				continue;
			}

			const auto& extractor = world.get<RenderDataExtractor>(slot.type_id);
			out.push_back(extractor.make_buffer(gpu, usage));
		}
	};

	fill(layout.vert_storage,   SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, result.vert_storage);
	fill(layout.frag_storage,   SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, result.frag_storage);
	fill(layout.vertex_buffers, SDL_GPU_BUFFERUSAGE_VERTEX,                result.vertex_buffers);

	if (layout.geometry) {
		const auto& geometry = world.get<RenderGeometryExtractor>(layout.geometry);

		result.geometry_vertices = geometry.make_vertices(gpu);
		result.geometry_indices  = geometry.make_indices(gpu);
	}

	return result;
}

RenderPipelineDesc se::make_pipeline_desc(SDL_GPUDevice* device, const SDL_GPUGraphicsPipelineCreateInfo& info, flecs::entity_t layout_entity) {
	RenderPipelineDesc desc;

	desc.device          = device;
	desc.vertex_shader   = info.vertex_shader;
	desc.fragment_shader = info.fragment_shader;

	const auto& input = info.vertex_input_state;

	if (input.vertex_buffer_descriptions) {
		desc.vertex_buffers.assign(input.vertex_buffer_descriptions, input.vertex_buffer_descriptions + input.num_vertex_buffers);
	}

	if (input.vertex_attributes) {
		desc.vertex_attributes.assign(input.vertex_attributes, input.vertex_attributes + input.num_vertex_attributes);
	}

	desc.primitive_type      = info.primitive_type;
	desc.rasterizer_state    = info.rasterizer_state;
	desc.depth_stencil_state = info.depth_stencil_state;

	if (info.target_info.num_color_targets > 0 && info.target_info.color_target_descriptions) {
		desc.blend_state = info.target_info.color_target_descriptions[0].blend_state;
	}

	desc.layout_entity = layout_entity;

	return desc;
}

SDL_GPUGraphicsPipeline* RenderPipelineCache::get(flecs::entity_t desc_entity, const RenderPipelineDesc& desc, const RenderTargetFormat& target) {
	const Key key{
		.desc   = desc_entity,
		.target = target
	};

	if (const auto found = pipelines.find(key); found != pipelines.end()) {
		return found->second;
	}

	const SDL_GPUColorTargetDescription color_target{
		.format      = target.color,
		.blend_state = desc.blend_state,
	};

	const SDL_GPUGraphicsPipelineCreateInfo info{
		.vertex_shader   = desc.vertex_shader,
		.fragment_shader = desc.fragment_shader,
		.vertex_input_state = {
			.vertex_buffer_descriptions = desc.vertex_buffers.data(),
			.num_vertex_buffers         = static_cast<Uint32>(desc.vertex_buffers.size()),
			.vertex_attributes          = desc.vertex_attributes.data(),
			.num_vertex_attributes      = static_cast<Uint32>(desc.vertex_attributes.size()),
		},
		.primitive_type    = desc.primitive_type,
		.rasterizer_state  = desc.rasterizer_state,
		.multisample_state = { .sample_count = target.samples },
		// no depth target: no depth test either, whatever the description asks for
		.depth_stencil_state = target.has_depth() ? desc.depth_stencil_state : SDL_GPUDepthStencilState{},
		.target_info = {
			.color_target_descriptions = target.has_color() ? &color_target : nullptr,
			.num_color_targets         = target.has_color() ? 1u : 0u,
			.depth_stencil_format      = target.depth,
			.has_depth_stencil_target  = target.has_depth(),
		},
	};

	auto* pipeline = SDL_CreateGPUGraphicsPipeline(device, &info);

	if (!pipeline) {
		spdlog::error("[render]: pipeline creation failed (desc {}, color {}, depth {}): {}",
			desc_entity, static_cast<int>(target.color), static_cast<int>(target.depth), SDL_GetError());
	}

	pipelines.emplace(key, pipeline);

	return pipeline;
}

void RenderPipelineCache::invalidate(flecs::entity_t desc_entity) {
	std::erase_if(pipelines, [&](const auto& entry) {
		if (entry.first.desc != desc_entity) {
			return false;
		}

		// SDL defers the release until the GPU is done with the pipeline
		if (device && entry.second) {
			SDL_ReleaseGPUGraphicsPipeline(device, entry.second);
		}

		return true;
	});
}

RenderPipelineCache::~RenderPipelineCache() {
	if (!device) {
		return;
	}

	for (const auto& [_, pipeline] : pipelines) {
		if (pipeline) {
			SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
		}
	}
}

// Projection of one shadow view and the world size of one shadow texel at unit distance from the
// light (for the normal offset bias in the shader).
struct ShadowProjection {
	glm::mat4 view_proj;
	float texel_at_unit_distance;
};

// Guard band: the field of view is widened so that the inner tile_size - 2 * guard texels cover exactly
// the face (or the cone), and PCF taps next to its edge stay inside the tile.
constexpr float SHADOW_TILE_GUARD = 2.f;

// One point shadow cube face (+X, -X, +Y, -Y, +Z, -Z). Orientation (up vector) is arbitrary:
// sampling selects the face by the major axis and reprojects with this same matrix.
ShadowProjection point_shadow_projection(const glm::vec3& position, std::uint8_t face, const PointLight& light, const ShadowAtlas& atlas) {
	static const std::array<glm::vec3, 6> directions = {
		glm::vec3{  1.f,  0.f,  0.f },
		glm::vec3{ -1.f,  0.f,  0.f },
		glm::vec3{  0.f,  1.f,  0.f },
		glm::vec3{  0.f, -1.f,  0.f },
		glm::vec3{  0.f,  0.f,  1.f },
		glm::vec3{  0.f,  0.f, -1.f },
	};

	static const std::array<glm::vec3, 6> ups = {
		glm::vec3{ 0.f, 1.f,  0.f },
		glm::vec3{ 0.f, 1.f,  0.f },
		glm::vec3{ 0.f, 0.f, -1.f },
		glm::vec3{ 0.f, 0.f,  1.f },
		glm::vec3{ 0.f, 1.f,  0.f },
		glm::vec3{ 0.f, 1.f,  0.f },
	};

	const auto tile     = static_cast<float>(atlas.tile_size);
	const auto tan_half = tile / (tile - 2.f * SHADOW_TILE_GUARD); // tan(45 deg) widened by the guard band

	const auto view = glm::lookAt(position, position + directions[face], ups[face]);
	const auto proj = glm::perspectiveZO(2.f * std::atan(tan_half), 1.f, light.shadow_near, light.shadow_far);

	return { proj * view, 2.f * tan_half / tile };
}

// Spot light shadow: a perspective view along the spot direction covering the outer cone.
ShadowProjection spot_shadow_projection(const glm::vec3& position, const SpotLight& light, const ShadowAtlas& atlas) {
	const auto tile      = static_cast<float>(atlas.tile_size);
	const auto half_cone = glm::radians(glm::clamp(light.outer_cut_off_angle, 1.f, 85.f));
	const auto tan_half  = std::tan(half_cone) * tile / (tile - 2.f * SHADOW_TILE_GUARD);

	const auto length    = glm::length(light.direction);
	const auto direction = length > 1e-5f ? light.direction / length : glm::vec3(0.f, 0.f, -1.f);
	const auto up        = std::abs(direction.y) > 0.99f ? glm::vec3(0.f, 0.f, 1.f) : glm::vec3(0.f, 1.f, 0.f);

	const auto view = glm::lookAt(position, position + direction, up);
	const auto proj = glm::perspectiveZO(2.f * std::atan(tan_half), 1.f, light.shadow_near, light.shadow_far);

	return { proj * view, 2.f * tan_half / tile };
}

// Takes `count` atlas tiles for a shadow casting light and creates one child shadow view per tile.
void create_shadow_views(flecs::entity light, std::uint8_t count) {
	auto world  = light.world();
	auto& atlas = world.get_mut<ShadowAtlas>();

	if (atlas.free_tiles.size() < count) {
		spdlog::warn("[render]: shadow atlas is full ({} tiles), {} casts no shadow", atlas.tile_count(), light.path().c_str());
		return;
	}

	ShadowAllocation allocation{ .count = count };

	for (std::uint8_t i = 0; i < count; ++i) {
		allocation.tiles[i] = atlas.free_tiles.back();
		atlas.free_tiles.pop_back();
	}

	light.set(allocation);

	for (std::uint8_t face = 0; face < count; ++face) {
		world.entity(light, std::format("shadow_view_{}", face).c_str())
			.set<ShadowFace>({ face })
			.set<RenderView>({
				.viewport       = { .rect = atlas.tile_rect(allocation.tiles[face]) },
				.depth_texture  = atlas.texture,
				.load_op        = SDL_GPU_LOADOP_CLEAR,
				.depth_store_op = SDL_GPU_STOREOP_STORE,
				.format         = { .depth = SHADOW_DEPTH_FORMAT },
			})
			.add<ViewOf, ShadowPass>();
	}
}

RenderModule::RenderModule(flecs::world& world) {
	world.module<RenderModule>();

	world.import<CameraModule>();
	world.import<WindowModule>();

	// ---- Components ----

	world.component<RenderPhases>()
		.member(&RenderPhases::order, "order");

	world.component<RenderFrameState>()
		.add(flecs::Singleton);

	world.component<ViewUniform>();
	world.component<View2dUniform>();
	world.component<DirLightUniform>();
	world.component<LightData>();

	world.component<DirLight>()
		.member(&DirLight::direction, "direction")
		.member(&DirLight::ambient, "ambient")
		.member(&DirLight::diffuse, "diffuse")
		.member(&DirLight::specular, "specular")
		.add(flecs::With, world.component<RenderView>());

	world.component<PointLight>()
		.member(&PointLight::ambient, "ambient")
		.member(&PointLight::diffuse, "diffuse")
		.member(&PointLight::specular, "specular")
		.member(&PointLight::linear, "linear")
		.member(&PointLight::constant, "constant")
		.member(&PointLight::quadratic, "quadratic")
		.member(&PointLight::shadow_near, "shadow_near")
		.member(&PointLight::shadow_far, "shadow_far");

	world.component<CastShadows>();
	world.component<ShadowFace>()
		.member(&ShadowFace::face, "face");
	world.component<ShadowAllocation>();
	world.component<ShadowAtlas>()
		.add(flecs::Singleton);
	world.component<ShadowAtlasMap>();
	world.component<ShadowViewData>();

	world.component<SpotLight>()
		.member(&SpotLight::direction, "direction")
		.member(&SpotLight::ambient, "ambient")
		.member(&SpotLight::diffuse, "diffuse")
		.member(&SpotLight::specular, "specular")
		.member(&SpotLight::cut_off_angle, "cut_off_angle")
		.member(&SpotLight::outer_cut_off_angle, "outer_cut_off_angle")
		.member(&SpotLight::linear, "linear")
		.member(&SpotLight::constant, "constant")
		.member(&SpotLight::quadratic, "quadratic")
		.member(&SpotLight::shadow_near, "shadow_near")
		.member(&SpotLight::shadow_far, "shadow_far");

	world.component<PhongMaterial>()
		.member(&PhongMaterial::shininess, "shininess")
		.member(&PhongMaterial::diffuse_map_path, "diffuse_map_path")
		.member(&PhongMaterial::specular_map_path, "specular_map_path")
		.member(&PhongMaterial::normal_map_path, "normal_map_path")
		.add(flecs::OnInstantiate, flecs::Inherit);

	world.component<RenderPipelineDesc>()
		.add(flecs::OnInstantiate, flecs::Inherit);
	world.component<RenderPipelineCache>()
		.add(flecs::Singleton);
	world.component<RenderDevice>();
	world.component<RenderStats>()
		.add(flecs::Singleton);

	world.component<ClipContent>()
		.is_a<RectI>()
		.member(&ClipContent::min, "min")
		.member(&ClipContent::max, "max");

	world.component<Skybox>();
	world.component<Opaque3d>();
	world.component<Transparent3d>().set<PhaseSort>({ PhaseSort::Mode::BackToFront });
	world.component<Opaque2d>();
	world.component<Transparent2d>().set<PhaseSort>({ PhaseSort::Mode::BackToFront });
	world.component<TransparentUi>().set<PhaseSort>({ PhaseSort::Mode::Ascending });

	world.component<HDR>()
		.member(&HDR::enabled, "enabled")
		.member(&HDR::exposure, "exposure");
	world.component<RenderPass>();
	world.component<ShadowPass>()
		.add(flecs::With, world.component<RenderPass>());
	world.component<MainPass>()
		.add(flecs::With, world.component<RenderPass>());
	world.component<ToneMappingPass>()
		.add(flecs::With, world.component<RenderPass>())
		.add(flecs::With, world.component<HDR>());

	world.component<RenderCandidates>();
	world.component<GlobalRenderBuffer>();
	world.component<GlobalRenderTexture>();
	world.component<ShadowMap>();
	world.component<WhiteTexture>();

	// every view owns its per-layout buffers and its view uniforms (per-view data)
	world.component<RenderView>()
		.add(flecs::With, world.component<ViewRenderBuffers>())
		.add(flecs::With, world.component<ViewUniform>())
		.add(flecs::With, world.component<View2dUniform>());
	world.component<Shader>()
		.add(flecs::OnInstantiate, flecs::Inherit);

	world.component<RenderPasses>()
		.member(&RenderPasses::order, "order");

	// ---- Observers ----

	world.observer<Window, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnRemove)
		.each([&world](Window& window, RenderDevice& render_device) {
			if (!window.handle) {
				return;
			}

			SDL_ReleaseWindowFromGPUDevice(render_device.gpu, window.handle);
			SDL_DestroyWindow(window.handle);
		});

	world.observer<Camera>()
		.without<RenderView>()
		.event(flecs::OnAdd)
		.each([](flecs::entity entity, Camera& camera) {
			entity.add<RenderView>();
			entity.add<ViewOf, MainPass>();
		});

	world.observer<Camera3d, Window, RenderDevice>()
		.with<RenderTarget>("$target")
		.term_at(1).src("$target")
		.term_at(2).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](Camera3d& camera, Window& window, RenderDevice& device) {
			auto depth_texture_create_info = SDL_GPUTextureCreateInfo{
				.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
				.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,
				.width = static_cast<Uint32>(window.width),
				.height = static_cast<Uint32>(window.height),
				.layer_count_or_depth = 1,
				.num_levels = 1,
			};

			camera.depth_texture = SDL_CreateGPUTexture(device.gpu, &depth_texture_create_info);
			camera.depth_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
		});

	world.observer<Camera, Camera3d, RenderDevice>()
		.term_at(2).src<RenderDevice>()
		.event<WindowResize>()
		.each([](flecs::iter& it, size_t i, Camera&, Camera3d& camera, RenderDevice& device) {
			const auto eventData = it.param<WindowResize>();

			if (camera.depth_texture) {
				SDL_ReleaseGPUTexture(device.gpu, camera.depth_texture);
			}

			auto depth_texture_create_info = SDL_GPUTextureCreateInfo{
				.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
				.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET,
				.width = static_cast<Uint32>(eventData->width),
				.height = static_cast<Uint32>(eventData->height),
				.layer_count_or_depth = 1,
				.num_levels = 1,
			};

			camera.depth_texture = SDL_CreateGPUTexture(device.gpu, &depth_texture_create_info);
			camera.depth_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM;
		});

	world.observer<Camera, HDR, RenderDevice>()
		.term_at(2).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::entity entity, Camera& camera, HDR& hdr, RenderDevice& device) {
			auto depth_texture_create_info = SDL_GPUTextureCreateInfo{
				.format = SHADOW_DEPTH_FORMAT,
				.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
				.width = static_cast<Uint32>(1024),
				.height = static_cast<Uint32>(1024),
				.layer_count_or_depth = 1,
				.num_levels = 1,
			};

			//view.depth_texture = SDL_CreateGPUTexture(device.gpu, &depth_texture_create_info);
			entity.world().entity(entity, "hdr_veiw")
				.set<RenderView>({

				})
				.add<ViewOf, ToneMappingPass>();
		});

	// A pipeline description changed or was removed: its cached pipelines are stale.
	world.observer<const RenderPipelineDesc>()
		.event(flecs::OnSet)
		.event(flecs::OnRemove)
		.each([](flecs::entity entity, const RenderPipelineDesc&) {
			if (auto* cache = entity.world().try_get_mut<RenderPipelineCache>()) {
				cache->invalidate(entity.id());
			}
		});

	// Shadow casting lights take atlas tiles and get child shadow views: 6 for a point light
	// (one per cube face), 1 for a spot light.
	world.observer<const PointLight>()
		.with<CastShadows>()
		.without<ShadowAllocation>()
		.event(flecs::OnAdd)
		.each([](flecs::entity light, const PointLight&) {
			create_shadow_views(light, 6);
		});

	world.observer<const SpotLight>()
		.with<CastShadows>()
		.without<ShadowAllocation>()
		.event(flecs::OnAdd)
		.each([](flecs::entity light, const SpotLight&) {
			create_shadow_views(light, 1);
		});

	// The light stops casting shadows: drop its allocation (the observer below frees the tiles).
	world.observer<const PointLight>()
		.with<CastShadows>()
		.event(flecs::OnRemove)
		.each([](flecs::entity light, const PointLight&) {
			light.remove<ShadowAllocation>();
		});

	world.observer<const SpotLight>()
		.with<CastShadows>()
		.event(flecs::OnRemove)
		.each([](flecs::entity light, const SpotLight&) {
			light.remove<ShadowAllocation>();
		});

	// Frees the atlas tiles and removes the shadow views. On entity deletion the children are
	// already deleted through ChildOf, so only the tiles are returned.
	world.observer<const ShadowAllocation>()
		.event(flecs::OnRemove)
		.each([](flecs::entity light, const ShadowAllocation& allocation) {
			auto& atlas = light.world().get_mut<ShadowAtlas>();

			for (std::uint8_t i = 0; i < allocation.count; ++i) {
				atlas.free_tiles.push_back(allocation.tiles[i]);
			}

			light.children([](flecs::entity child) {
				if (child.has<ShadowFace>()) {
					child.destruct();
				}
			});
		});

	world.observer<RenderView, RenderDevice>()
		.with<DirLight>().filter()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::entity entity, RenderView& view, RenderDevice& device) {
			auto depth_texture_create_info = SDL_GPUTextureCreateInfo{
				.format = SHADOW_DEPTH_FORMAT,
				.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
				.width = static_cast<Uint32>(1024),
				.height = static_cast<Uint32>(1024),
				.layer_count_or_depth = 1,
				.num_levels = 1,
			};

			view.depth_texture = SDL_CreateGPUTexture(device.gpu, &depth_texture_create_info);
			view.format        = { .depth = SHADOW_DEPTH_FORMAT };

			// single directional light: the most recently created one takes the ShadowMap slot
			entity.world().set<GlobalRenderTexture, ShadowMap>({ view.depth_texture });

			entity.add<ViewOf, ShadowPass>();
		});

	// Releases the shadow map when the light (or its view) goes away; idempotent, since deleting
	// the entity removes both DirLight and RenderView. SDL defers the release until the GPU is done.
	world.observer<DirLight, RenderView, RenderDevice>()
		.term_at(2).src<RenderDevice>()
		.event(flecs::OnRemove)
		.each([](flecs::entity entity, DirLight&, RenderView& view, RenderDevice& device) {
			if (!view.depth_texture) {
				return;
			}

			auto world = entity.world();

			// clear the registry slot only if it still points to this light's map
			if (auto* shadow_map = world.try_get_mut<GlobalRenderTexture>(world.id<ShadowMap>())) {
				if (shadow_map->texture == view.depth_texture) {
					shadow_map->texture = nullptr;
				}
			}

			SDL_ReleaseGPUTexture(device.gpu, view.depth_texture);

			view.depth_texture = nullptr;
		});

	world.observer<ToneMappingPass, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::entity entity, ToneMappingPass, RenderDevice& device) {
			auto world = entity.world();

			auto shader_entity = world.entity("tone_mapping_shader");
			auto pipeline_entity = world.entity(shader_entity, "tone_mapping_pipeline");
			auto layout_entity = world.entity(pipeline_entity, "tone_mapping_layout");
			auto view_entity = world.entity(entity, "tone_mapping_view")
				.set<RenderView>({
					.load_op = SDL_GPU_LOADOP_LOAD,
				})
				.add<ViewOf, ToneMappingPass>();

			auto layout = RenderBufferLayout{
				.frag_uniforms = {
					{ .type_id = world.id<ViewUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.frag_textures = {
					{ .global_id = world.id<RenderTargetTexture>(), .source = RenderTextureSlot::Source::Global },
				},
			}.items_from<ExtractedRenderTarget>();

			auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/hdr.vert.msl", layout);
			auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/hdr.frag.msl", layout);

			SDL_GPUColorTargetDescription color_target_description{
			};

			std::array<SDL_GPUVertexAttribute, 2> vertex_attrs{
				SDL_GPUVertexAttribute{
					.location = 0,
					.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
					.offset = offsetof(Vertex3d, position),
				},
				SDL_GPUVertexAttribute{
					.location = 1,
					.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
					.offset = offsetof(Vertex3d, uv),
				}
			};

			SDL_GPUVertexBufferDescription vertex_buffer_description{
				.slot = 0,
				.pitch = sizeof(Vertex3d),
				.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
			};

			SDL_GPUGraphicsPipelineCreateInfo pipeline_create_info{
				.vertex_shader = vert_shader,
				.fragment_shader = frag_shader,
				.vertex_input_state = {
					.vertex_buffer_descriptions = &vertex_buffer_description,
					.num_vertex_buffers = 1,
					.vertex_attributes = vertex_attrs.data(),
					.num_vertex_attributes = vertex_attrs.size(),
				},
				.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
				.rasterizer_state = {
					.cull_mode = SDL_GPU_CULLMODE_BACK,
				},
				// formats come from the view: RenderPipelineCache creates the pipeline per target format
				.target_info = {
					.color_target_descriptions = &color_target_description,
					.num_color_targets = 1,
				},
			};

			SDL_GPUSamplerCreateInfo sampler_info{};

			auto sampler  = SDL_CreateGPUSampler(device.gpu, &sampler_info);

			layout.frag_textures[0].sampler = sampler;

			layout_entity.set(layout);

			pipeline_entity.set(make_pipeline_desc(device.gpu, pipeline_create_info, layout_entity));

			shader_entity.set<PassPipeline, ToneMappingPass>({
				.pipeline = pipeline_entity,
				.phase = world.id<Opaque2d>(),
			});

			world.set<ToneMappingRenderer>({
				.shader_entity = shader_entity,
			});
		});

	world.system<Window, RenderDevice>()
		.with<FreshWindow>()
		.term_at(1).src<RenderDevice>()
		.kind(Phases::Update)
		.each([](flecs::entity entity, Window& window, RenderDevice& render_device) {
			if (!SDL_ClaimWindowForGPUDevice(render_device.gpu, window.handle)) {
				spdlog::error("[render]: failed to claim window for the GPU device: {}", SDL_GetError());
			}

			SDL_GPUPresentMode presentMode = SDL_GPU_PRESENTMODE_VSYNC;
			// TODO
			//if (SDL_WindowSupportsGPUPresentMode(render_device.gpu, window.handle, SDL_GPU_PRESENTMODE_IMMEDIATE)) {
			//	presentMode = SDL_GPU_PRESENTMODE_IMMEDIATE;
			//}
			//else if (SDL_WindowSupportsGPUPresentMode(render_device.gpu, window.handle, SDL_GPU_PRESENTMODE_MAILBOX)) {
			//	presentMode = SDL_GPU_PRESENTMODE_MAILBOX;
			//}

			if (!SDL_SetGPUSwapchainParameters(render_device.gpu, window.handle, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode)) {
				spdlog::error("[render]: failed to set swapchain params: {}", SDL_GetError());
			}

			entity.remove<FreshWindow>();
		});


	// ---- Phases::PostUpdate ----

	// Candidates live for one frame: modules fill them in CollectRenderData.
	world.system<RenderCandidates>()
		.term_at(0).src<RenderCandidates>()
		.kind(Phases::PostUpdate)
		.each([](RenderCandidates& candidates) {
			candidates.items.clear();
		});

	auto pass_q = world.query_builder<const RenderPhases>()
		.with<RenderPass>()
		.with("$pass_id")
		.build();

	// Binds a view to its pass: (BoundTo, pass) and one (RenderItems, phase) queue per pass phase.
	// Runs in PostUpdate so the queue (SortRenderData) sees a new view in the same frame.
	world.system<ViewOf>()
		.term_at(0).second(flecs::Wildcard)
		.without<BoundTo>(flecs::Any)
		.kind(Phases::PostUpdate)
		.run([pass_q](flecs::iter& view_it) {
			while (view_it.next()) {
				for (auto i : view_it) {
					const auto pass_id = view_it.pair(0).second();
					const auto view_entity = view_it.entity(i);

					pass_q.set_var("pass_id", pass_id).each([&](flecs::entity pass_entity, const RenderPhases& phases) {
						view_entity.add<BoundTo>(pass_entity);

						for (const auto phase : phases.order) {
							view_entity.add<RenderItems>(phase);
						}
					});
				}
			}
		});

	// ---- Phases::CollectRenderData ----

	auto point_light_q = world.query<const PointLight, const GlobalTransform, const ShadowAllocation*>();
	auto spot_light_q = world.query<const SpotLight, const GlobalTransform, const ShadowAllocation*>();

	// Shadow views follow their light: view_proj from the parent's position, direction and shadow range.
	world.system<RenderView, const ShadowFace, const PointLight, const GlobalTransform, const ShadowAtlas>()
		.term_at(2).parent()
		.term_at(3).parent()
		.term_at(4).src<ShadowAtlas>()
		.kind(Phases::CollectRenderData)
		.each([](RenderView& view, const ShadowFace& face, const PointLight& light, const GlobalTransform& transform, const ShadowAtlas& atlas) {
			view.view_proj = point_shadow_projection(transform.translation, face.face, light, atlas).view_proj;
		});

	world.system<RenderView, const ShadowFace, const SpotLight, const GlobalTransform, const ShadowAtlas>()
		.term_at(2).parent()
		.term_at(3).parent()
		.term_at(4).src<ShadowAtlas>()
		.kind(Phases::CollectRenderData)
		.each([](RenderView& view, const ShadowFace&, const SpotLight& light, const GlobalTransform& transform, const ShadowAtlas& atlas) {
			view.view_proj = spot_shadow_projection(transform.translation, light, atlas).view_proj;
		});

	// Lights: fill the global buffers; the shared upload system in PrepareRenderData uploads them.
	// Runs after CalcTransform, so the light positions are those of the current frame.
	world.system<LightData>()
		.term_at(0).src<LightData>()
		.kind(Phases::CollectRenderData)
		.each([point_light_q, spot_light_q](flecs::iter& it, size_t, LightData& light_data) {
			auto world = it.world();

			auto& point_lights = global_buffer<PhongPointLight>(world, world.id<PhongPointLight>());
			auto& spot_lights  = global_buffer<PhongSpotLight>(world, world.id<PhongSpotLight>());
			auto& shadow_views = global_buffer<ShadowViewData>(world, world.id<ShadowViewData>());

			const auto& atlas = world.get<ShadowAtlas>();

			point_lights.clear();
			spot_lights.clear();
			shadow_views.clear();

			// the same projections the shadow views render with: sampling reprojects into the tile
			auto push_shadow_view = [&](const ShadowProjection& projection, std::uint32_t tile) {
				shadow_views.push_back({
					.view_proj = projection.view_proj,
					.uv_rect   = atlas.uv_rect(tile),
					.params    = glm::vec4(projection.texel_at_unit_distance, 0.f, 0.f, 0.f),
				});
			};

			point_light_q.each([&](const PointLight& light, const GlobalTransform& transform, const ShadowAllocation* shadow) {
				std::int32_t shadow_index = -1;

				if (shadow && shadow->count == 6) {
					shadow_index = static_cast<std::int32_t>(shadow_views.total_size());

					for (std::uint8_t face = 0; face < 6; ++face) {
						push_shadow_view(point_shadow_projection(transform.translation, face, light, atlas), shadow->tiles[face]);
					}
				}

				point_lights.push_back({
					.position = glm::vec4(transform.translation, 0.f),
					.ambient = light.ambient,
					.diffuse = light.diffuse,
					.specular = light.specular,
					.linear = light.linear,
					.constant = light.constant,
					.quadratic = light.quadratic,
					.shadow_index = shadow_index,
				});
			});

			spot_light_q.each([&](const SpotLight& light, const GlobalTransform& transform, const ShadowAllocation* shadow) {
				std::int32_t shadow_index = -1;

				if (shadow && shadow->count == 1) {
					shadow_index = static_cast<std::int32_t>(shadow_views.total_size());

					push_shadow_view(spot_shadow_projection(transform.translation, light, atlas), shadow->tiles[0]);
				}

				spot_lights.push_back({
					.position = glm::vec4(transform.translation, 0.f),
					.direction = glm::vec4(light.direction, 0.f),
					.ambient = light.ambient,
					.diffuse = light.diffuse,
					.specular = light.specular,
					// the shader compares cosines: theta = dot(light_dir, -spot_dir)
					.cut_off_angle = glm::cos(glm::radians(light.cut_off_angle)),
					.outer_cut_off_angle = glm::cos(glm::radians(light.outer_cut_off_angle)),
					.linear = light.linear,
					.constant = light.constant,
					.quadratic = light.quadratic,
					.shadow_index = shadow_index,
				});
			});

			light_data.point_light_count = static_cast<uint32_t>(point_lights.total_size());
			light_data.spot_light_count  = static_cast<uint32_t>(spot_lights.total_size());
		});

	// ---- Phases::SortRenderData ----

	// Queue: distributes candidates to the phases of every view. Pipeline and phase are chosen
	// by pass kind through the (PassPipeline, <pass kind>) pairs on the shader entity.
	// Must be declared before the batcher: within a phase systems run in declaration order.
	world.system<const RenderView>()
		.with<BoundTo>(flecs::Wildcard)
		.kind(Phases::SortRenderData)
		.each([](flecs::iter& it, size_t i, const RenderView&) {
			auto world = it.world();
			auto view  = it.entity(i);
			auto pass  = view.target<BoundTo>();

			const auto& phases     = pass.get<RenderPhases>();
			const auto& candidates = world.get<RenderCandidates>().items;

			for (const auto phase : phases.order) {
				if (auto* items = view.try_get_mut<RenderItems>(phase)) {
					items->clear();
				}
			}

			struct Variant {
				const PassPipeline* pass_pipeline = nullptr; // nullptr: the shader does not draw in this pass
				flecs::entity_t layout_entity = 0;

				// the view's (RenderItems, phase) queue; nullptr: the variant's phase is not in this pass
				RenderItems* items = nullptr;
			};

			// shader -> its variant for this pass; a view sees only a handful of shaders per frame
			std::unordered_map<flecs::entity_t, Variant> variants;

			auto find_variant = [&](flecs::entity_t shader_id) -> const Variant& {
				auto [entry, inserted] = variants.try_emplace(shader_id);
				auto& variant = entry->second;

				if (!inserted) {
					return variant;
				}

				const auto shader = world.entity(shader_id);

				shader.each<PassPipeline>([&](flecs::entity kind) {
					if (!variant.pass_pipeline && pass.has(kind)) {
						variant.pass_pipeline = shader.try_get<PassPipeline>(kind);
					}
				});

				if (variant.pass_pipeline) {
					const auto* pipeline = world.entity(variant.pass_pipeline->pipeline).try_get<RenderPipelineDesc>();

					if (!pipeline) {
						// the variant points to an entity without RenderPipelineDesc: the shader does not draw in this pass
						spdlog::error("[render]: shader {} variant for pass {}: pipeline {} has no RenderPipelineDesc",
							world.entity(shader_id).path().c_str(), pass.path().c_str(), world.entity(variant.pass_pipeline->pipeline).path().c_str());

						variant.pass_pipeline = nullptr;
					}
					else {
						variant.layout_entity = pipeline->layout_entity;
						variant.items = view.try_get_mut<RenderItems>(variant.pass_pipeline->phase);
					}
				}

				return variant;
			};

			for (const auto& candidate : candidates) {
				if (!candidate.shader_entity) {
					continue;
				}

				const auto& variant = find_variant(candidate.shader_entity);

				if (!variant.items) {
					continue;
				}

				auto* items = variant.items;

				// TODO: per-view frustum culling goes here

				auto& item = items->emplace_back(candidate);

				item.pipeline_entity = variant.pass_pipeline->pipeline;
				item.layout_entity   = variant.layout_entity;
			}
		});

	world.system<RenderItems>()
		.term_at(0).second(flecs::Wildcard)
		.kind(Phases::SortRenderData)
		.each([](flecs::iter& it, size_t i, RenderItems& items) {
			const auto phase = it.pair(0).second();
			const auto* sort = phase.try_get<PhaseSort>();

			auto order_key = [](const RenderItem& i) {
				return std::tie(i.pipeline_entity, i.textures, i.first_index, i.num_indices, i.vertex_offset, i.sort_value);
			};

			// everything the render loop reads only from the batch head must be part of this
			auto same_batch = [](const RenderItem& a, const RenderItem& b) {
				return a.batchable && b.batchable
					&& a.pipeline_entity == b.pipeline_entity
					&& a.textures        == b.textures
					&& a.scissor         == b.scissor
					&& a.first_index     == b.first_index
					&& a.num_indices     == b.num_indices
					&& a.vertex_offset   == b.vertex_offset;
			};

			const auto mode = sort ? sort->mode : PhaseSort::Mode::Batch;

			switch (mode) {
			case PhaseSort::Mode::BackToFront:
				std::ranges::sort(items, std::greater<>{}, &RenderItem::sort_value);
				break;
			case PhaseSort::Mode::Ascending:
				std::ranges::stable_sort(items, std::less<>{}, &RenderItem::sort_value);
				break;
			case PhaseSort::Mode::Batch:
				std::ranges::sort(items, {}, order_key);
				break;
			}

			size_t head = 0;
			for (size_t i = 0; i < items.size(); ++i) {
				items[i].batch_size = 0;
				items[i].num_instances = 0;

				if (i == 0 || !same_batch(items[head], items[i])) {
					head = i;
				}

				items[head].batch_size += 1;
				items[head].num_instances += 1;
			}
		});

	// ---- Phases::PrepareRenderData ----

	// Extraction and upload: per view, by the layouts of its items.
	world.system<ViewRenderBuffers, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.with<BoundTo>(flecs::Wildcard)
		.kind(Phases::PrepareRenderData)
		.each([](flecs::iter& it, size_t i, ViewRenderBuffers& vb, RenderDevice& device) {
			auto world = it.world();
			auto view  = it.entity(i);
			auto pass  = view.target<BoundTo>();
			const auto& phases = pass.get<RenderPhases>();

			// Everything that depends only on the layout is resolved once per view per frame.
			// unordered_map does not invalidate references to its elements on growth, so
			// pointers to ResolvedLayout and LayoutBuffers are safe to keep for the whole call.
			struct ResolvedLayout {
				const RenderBufferLayout* layout = nullptr;
				ItemSpan items;

				// Local slots only, in slot order
				std::vector<const RenderDataExtractor*> vert_storage;
				std::vector<const RenderDataExtractor*> frag_storage;
				std::vector<const RenderDataExtractor*> vertex_buffers;

				const RenderGeometryExtractor* geometry = nullptr;

				LayoutBuffers* buffers = nullptr;

				uint32_t next_instance = 0; // shared by all phases of this view
			};

			std::unordered_map<flecs::entity_t, ResolvedLayout> resolved;

			auto resolve = [&](flecs::entity_t layout_entity) -> ResolvedLayout& {
				auto [entry, inserted] = resolved.try_emplace(layout_entity);
				auto& r = entry->second;

				if (!inserted) {
					return r;
				}

				r.layout = &world.entity(layout_entity).get<RenderBufferLayout>();
				r.items  = r.layout->items(world);

				auto collect = [&](const std::vector<RenderBufferSlot>& slots, std::vector<const RenderDataExtractor*>& out) {
					for (const auto& s : slots) {
						if (s.source != RenderBufferSlot::Source::Local) {
							continue;
						}

						const auto* extractor = &world.get<RenderDataExtractor>(s.type_id);

						assert(extractor->item_type == r.layout->item_type && "extractor item type does not match layout");

						out.push_back(extractor);
					}
				};

				collect(r.layout->vert_storage,   r.vert_storage);
				collect(r.layout->frag_storage,   r.frag_storage);
				collect(r.layout->vertex_buffers, r.vertex_buffers);

				if (r.layout->geometry) {
					r.geometry = &world.get<RenderGeometryExtractor>(r.layout->geometry);

					assert(r.geometry->item_type == r.layout->item_type && "geometry extractor item type does not match layout");
				}

				// lazy buffer creation: this mutates component data, not structure, so it applies immediately
				auto [buffers, created] = vb.layout_buffers.try_emplace(layout_entity);
				if (created) {
					buffers->second = make_layout_buffers(world, *r.layout, device.gpu);
				}
				r.buffers = &buffers->second;

				return r;
			};

			for (auto& [_, lb] : vb.layout_buffers) {
				lb.for_each([](IGPUBuffer& b) { b.clear(); });
			}

			// One item = one instance. The batch head (batch_size > 0) gets first_instance;
			// the batcher places the tails right after it, so their instances land in the buffer contiguously.
			for (const auto phase : phases.order) {
				auto* items = view.try_get_mut<RenderItems>(phase);

				if (!items) {
					continue;
				}

				for (auto& item : *items) {
					if (!item.layout_entity) {
						continue;
					}

					auto& r = resolve(item.layout_entity);

					if (item.batch_size > 0) {
						item.first_instance = r.next_instance;
					}

					const void* data = r.items.at(item.extracted_index);

					for (size_t j = 0; j < r.vert_storage.size(); ++j) {
						r.vert_storage[j]->callback(*r.buffers->vert_storage[j], data);
					}
					for (size_t j = 0; j < r.frag_storage.size(); ++j) {
						r.frag_storage[j]->callback(*r.buffers->frag_storage[j], data);
					}
					for (size_t j = 0; j < r.vertex_buffers.size(); ++j) {
						r.vertex_buffers[j]->callback(*r.buffers->vertex_buffers[j], data);
					}

					// dynamic geometry: the item's draw range is known only here
					if (r.geometry) {
						const auto range = r.geometry->callback(*r.buffers->geometry_vertices, *r.buffers->geometry_indices, data);

						item.first_index   = range.first_index;
						item.num_indices   = range.num_indices;
						item.vertex_offset = range.vertex_offset;
					}

					++r.next_instance;
				}
			}

#ifndef NDEBUG
			// every instance data extractor must append exactly one element per item
			for (const auto& [_, r] : resolved) {
				for (const auto* buffers : { &r.buffers->vert_storage, &r.buffers->frag_storage, &r.buffers->vertex_buffers }) {
					for (const auto& b : *buffers) {
						assert(b->pending_size() == r.next_instance);
					}
				}
			}
#endif

			if (resolved.empty()) {
				return; // nothing to upload for this view this frame
			}

			auto* cmd  = SDL_AcquireGPUCommandBuffer(device.gpu);
			auto* copy = SDL_BeginGPUCopyPass(cmd);

			for (auto& [_, r] : resolved) {
				r.buffers->for_each([copy](IGPUBuffer& b) { b.upload(copy); });
			}

			SDL_EndGPUCopyPass(copy);

			if (!SDL_SubmitGPUCommandBuffer(cmd)) {
				spdlog::error("[render]: instance upload submit failed: {}", SDL_GetError());
			}
		});

	// Shared upload of the global buffers: everything modules appended this frame, in one copy pass.
	world.system<const GlobalRenderBuffer>()
		.term_at(0).second(flecs::Wildcard)
		.kind(Phases::PrepareRenderData)
		.run([](flecs::iter& it) {
			SDL_GPUDevice* gpu = it.world().get<RenderDevice>().gpu;

			SDL_GPUCommandBuffer* cmd = nullptr;
			SDL_GPUCopyPass* copy = nullptr;

			while (it.next()) {
				const auto entries = it.field<const GlobalRenderBuffer>(0);

				for (auto i : it) {
					auto* buffer = entries[i].buffer.get();

					if (!buffer || buffer->pending_size() == 0) {
						continue;
					}

					if (!copy) {
						cmd  = SDL_AcquireGPUCommandBuffer(gpu);
						copy = SDL_BeginGPUCopyPass(cmd);
					}

					buffer->upload(copy);
				}
			}

			if (!copy) {
				return;
			}

			SDL_EndGPUCopyPass(copy);

			if (!SDL_SubmitGPUCommandBuffer(cmd)) {
				spdlog::error("[render]: global buffers upload submit failed: {}", SDL_GetError());
			}
		});

	// ---- Phases::Clear ----

	world.system<RenderDevice, RenderFrameState>()
		.kind(Phases::Clear)
		.each([](RenderDevice& device, RenderFrameState& state) {
			state.command_buffer = SDL_AcquireGPUCommandBuffer(device.gpu);

			if (!state.command_buffer) {
				spdlog::info(SDL_GetError());
			}
		});

	world.system<Window, RenderFrameState, const RenderDevice>()
		.without<FreshWindow>()
		.term_at(2).src<RenderDevice>()
		.kind(Phases::Clear)
		.each([](Window& window, RenderFrameState& state, const RenderDevice& device) {
			window.swapchain_format = SDL_GetGPUSwapchainTextureFormat(device.gpu, window.handle);

			const auto flags = SDL_GetWindowFlags(window.handle);

			//if ((flags & SDL_WINDOW_HIDDEN) || (flags & SDL_WINDOW_MINIMIZED) || (flags & SDL_WINDOW_OCCLUDED)) {
			//	window.swapchain_texture = nullptr;
			//	return;
			//}

			// TODO: do not wait
			const auto ok = SDL_WaitAndAcquireGPUSwapchainTexture(state.command_buffer, window.handle, &window.swapchain_texture, nullptr, nullptr);

			if (!ok) {
				spdlog::info(SDL_GetError());

				return;
			}

			auto color_target = SDL_GPUColorTargetInfo{
				.texture = window.swapchain_texture,
				.clear_color = BLACK,
				.load_op = SDL_GPU_LOADOP_CLEAR,
				.store_op = SDL_GPU_STOREOP_STORE
			};

			auto clear_pass =  SDL_BeginGPURenderPass(state.command_buffer, &color_target, 1, nullptr);

			SDL_EndGPURenderPass(clear_pass);
		});

	// ---- Phases::Render ----

	world.system<DirLight, RenderView>()
		.kind(Phases::Render)
		.each([](flecs::iter& it, size_t, DirLight& dir_light, RenderView& view) {
			glm::vec3 dir = glm::normalize(dir_light.direction);
			glm::vec3 up = (glm::abs(glm::dot(dir, glm::vec3(0.0f, 1.0f, 0.0f))) > 0.99f)
				? glm::vec3(0.0f, 0.0f, 1.0f)
				: glm::vec3(0.0f, 1.0f, 0.0f);

			float extent     = 10.f;          // half size of the shadowed area
			float distance   = extent * 2.f;  // the light sits outside the area
			float near_plane = 0.1f;
			float far_plane  = distance + extent * 2.f;

			glm::vec3 scene_center = glm::vec3(0.f, 0.f, 0.f);
			glm::vec3 pos = scene_center - dir * distance;

			glm::mat4 light_view = glm::lookAt(pos, scene_center, up);
			glm::mat4 light_proj = glm::orthoZO(-extent, extent, -extent, extent, near_plane, far_plane); // [0, 1] depth (Metal)

			view.load_op = SDL_GPU_LOADOP_CLEAR;
			view.depth_store_op = SDL_GPU_STOREOP_STORE;
			view.view_proj = light_proj * light_view;

			auto world = it.world();

			auto& uniform = world.get_mut<DirLightUniform>();
			uniform.direction = glm::vec4(dir, 0.f);
			uniform.ambient   = dir_light.ambient;
			uniform.diffuse   = dir_light.diffuse;
			uniform.specular  = dir_light.specular;

			// light space matrix for the mesh vertex shader (LightInfo.dir_light_mat)
			world.get_mut<LightData>().dir_light_mat = view.view_proj;
		});

	// Camera view_proj (column vectors: proj * view):
	//   Camera3d:  perspective with [0, 1] depth (Metal / SDL GPU) * lookAt from Camera::view;
	//   otherwise: screen ortho projection * translation by the camera position.
	// View2dUniform: screen ortho projection * translation by the camera position, for every camera.
	world.system<Camera, RenderTexture, RenderView, View2dUniform, const Camera3d*, const GlobalTransform*>()
		.without<HDR>()
		.kind(Phases::Render)
		.each([](Camera& camera, RenderTexture& render_texture, RenderView& view, View2dUniform& view_2d, const Camera3d* camera3d, const GlobalTransform* transform) {
			view.load_op = SDL_GPU_LOADOP_CLEAR;

			const auto position = transform ? transform->translation : glm::vec3(0.f);

			view_2d.view_proj = camera.projection * glm::translate(glm::mat4(1.f), -position);

			if (camera3d) {
				const auto size   = camera.viewport.get_size();
				const auto aspect = size.y > 0.f ? size.x / size.y : 1.f;

				view.view_proj = glm::perspectiveZO(glm::radians(camera.fov), aspect, camera.near_plane, camera.far_plane) * camera.view;
			}
			else {
				view.view_proj = view_2d.view_proj;
			}
			view.viewport = {
				.rect = camera.viewport,
			};
			view.target_texture = render_texture.texture;
			view.format.color   = render_texture.format;
		});

	world.system<Camera, RenderTexture, RenderView, View2dUniform, const Camera3d*, const GlobalTransform*>()
		.with<HDR>()
		.kind(Phases::Render)
		.each([](Camera& camera, RenderTexture& render_texture, RenderView& view, View2dUniform& view_2d, const Camera3d* camera3d, const GlobalTransform* transform) {
			view.load_op = SDL_GPU_LOADOP_CLEAR;

			const auto position = transform ? transform->translation : glm::vec3(0.f);

			view_2d.view_proj = camera.projection * glm::translate(glm::mat4(1.f), -position);

			if (camera3d) {
				const auto size   = camera.viewport.get_size();
				const auto aspect = size.y > 0.f ? size.x / size.y : 1.f;

				view.view_proj = glm::perspectiveZO(glm::radians(camera.fov), aspect, camera.near_plane, camera.far_plane) * camera.view;
			}
			else {
				view.view_proj = view_2d.view_proj;
			}
			view.viewport = {
				.rect = camera.viewport,
			};
			view.target_texture = render_texture.texture;
			view.format.color   = render_texture.format;
		});

	world.system<Camera3d, RenderView>()
		.kind(Phases::Render)
		.each([](Camera3d& camera, RenderView& view) {
			view.depth_texture = camera.depth_texture;
			view.format.depth  = camera.depth_texture ? camera.depth_format : SDL_GPU_TEXTUREFORMAT_INVALID;
		});

	// ViewUniform on every view: the View source for layout uniform slots.
	// Declared after the systems computing view_proj (DirLight, Camera) and before the render loop.
	world.system<const RenderView, ViewUniform, const GlobalTransform*>()
		.kind(Phases::Render)
		.each([](flecs::iter& it, size_t, const RenderView& view, ViewUniform& uniform, const GlobalTransform* transform) {
			uniform = ViewUniform{
				.view_proj     = view.view_proj,
				.view_position = transform ? transform->translation : glm::vec3(0.f),
				.viewport      = view.viewport.rect.get_size(),
				.time          = static_cast<float>(it.world().get_info()->world_time_total),
				.delta_time    = it.delta_time(),
			};
		});

	auto view_q = world.query_builder<RenderView>()
		.group_by<BoundTo>()
		.build();

	// Render loop: everything bound comes from the layout of the item's pipeline.
	// The item's pipeline and layout are final (chosen by the queue by pass kind),
	// instance buffers are already uploaded in PrepareRenderData.
	world.system<RenderPasses, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.kind(Phases::Render)
		.each([view_q](flecs::entity renderer, RenderPasses& passes, RenderDevice& device) {
			auto world = renderer.world();
			const auto* white = world.try_get<GlobalRenderTexture>(world.id<WhiteTexture>());
			auto* white_texture = white ? white->texture : nullptr;
			const auto& frame_state = world.get<RenderFrameState>();
			auto& pipeline_cache = world.get_mut<RenderPipelineCache>();

			auto* cmd = frame_state.command_buffer;

			if (!cmd) {
				return;
			}

			auto resolve_global_buffer = [&](flecs::id_t id) -> IGPUBuffer* {
				const auto* global = world.try_get<GlobalRenderBuffer>(id);
				return global ? global->buffer.get() : nullptr;
			};

			auto resolve_global_texture = [&](flecs::id_t id) -> SDL_GPUTexture* {
				const auto* global = world.try_get<GlobalRenderTexture>(id);
				return global ? global->texture : nullptr;
			};

			std::vector<ViewRef> views;

			for (const auto pass_entity : passes.order) {
				const auto& phases = pass_entity.get<RenderPhases>();

				views.clear();
				view_q.set_group(pass_entity.id()).each([&](flecs::entity entity, const RenderView& view) {
					views.push_back({
						.entity = entity,
						.view = &view
					});
				});

				// views sharing targets end up adjacent, so they can share one render pass
				std::ranges::sort(views, std::less<>{}, [](const ViewRef& r) {
					return std::tuple{ r.view->order, r.view->target_texture, r.view->depth_texture, r.view->layer, r.entity.id() };
				});

				SDL_GPURenderPass* render_pass = nullptr;
				const RenderView* pass_view = nullptr; // view whose targets and load ops opened render_pass

				auto end_render_pass = [&] {
					if (render_pass) {
						SDL_EndGPURenderPass(render_pass);

						render_pass = nullptr;
						pass_view   = nullptr;
					}
				};

				for (const auto [view_entity, view] : views) {
					if (!view_entity.has<BoundTo>(pass_entity)) {
						continue;
					}

					if (!view->target_texture && !view->depth_texture) {
						continue;
					}

					// pipelines are created for view->format: it must describe the textures actually bound
					if ((view->target_texture != nullptr) != view->format.has_color() || (view->depth_texture != nullptr) != view->format.has_depth()) {
						static std::unordered_set<flecs::entity_t> reported;

						if (reported.insert(view_entity.id()).second) {
							spdlog::error("[render]: view {} skipped: RenderView::format does not match its target textures", view_entity.path().c_str());
						}

						continue;
					}

					const auto* view_buffers = view_entity.try_get<ViewRenderBuffers>();

					const glm::ivec2 viewport_origin = view->viewport.rect.min;
					const glm::ivec2 viewport_size   = view->viewport.rect.get_size();

					const bool has_viewport = viewport_size.x > 0 && viewport_size.y > 0;

					// continue the open pass only with an explicit viewport: without one the view
					// expects the full target, which a previous view may have narrowed
					const bool same_targets = render_pass && has_viewport
						&& pass_view->target_texture == view->target_texture
						&& pass_view->depth_texture  == view->depth_texture
						&& pass_view->layer          == view->layer;

					if (!same_targets) {
						end_render_pass();

						auto color_target = SDL_GPUColorTargetInfo{
							.texture = view->target_texture,
							.layer_or_depth_plane = view->layer,
							.clear_color = view->clear_color,
							.load_op = view->load_op,
							.store_op = SDL_GPU_STOREOP_STORE
						};
						auto depth_stencil_target = SDL_GPUDepthStencilTargetInfo{
							.texture = view->depth_texture,
							.clear_depth = 1.f,
							.load_op = SDL_GPU_LOADOP_CLEAR,
							.store_op = view->depth_store_op,
							.layer = view->layer,
						};

						render_pass = SDL_BeginGPURenderPass(cmd,
							view->target_texture ? &color_target : nullptr,
							view->target_texture ? 1 : 0,
							view->depth_texture ? &depth_stencil_target : nullptr
						);
						pass_view = view;
					}

					if (has_viewport) {
						const auto gpu_viewport = SDL_GPUViewport{
							.x = static_cast<float>(viewport_origin.x),
							.y = static_cast<float>(viewport_origin.y),
							.w = static_cast<float>(viewport_size.x),
							.h = static_cast<float>(viewport_size.y),
							.min_depth = view->viewport.min_depth,
							.max_depth = view->viewport.max_depth,
						};
						const auto scissor = SDL_Rect{ viewport_origin.x, viewport_origin.y, viewport_size.x, viewport_size.y };

						SDL_SetGPUViewport(render_pass, &gpu_viewport);
						SDL_SetGPUScissor(render_pass, &scissor);
					}

					SDL_PushGPUDebugGroup(cmd, std::format("view: {}", view_entity.name().size() != 0 ? std::string(view_entity.name()) : std::to_string(view_entity.id())).c_str());

					// --- resource binding by layout slots ---

					auto bind_storage = [&](const std::vector<RenderBufferSlot>& slots, const std::vector<std::unique_ptr<IGPUBuffer>>& locals, auto bind_fn) -> bool {
						std::array<SDL_GPUBuffer*, 8> handles{};
						assert(slots.size() <= handles.size());

						size_t local = 0;

						for (size_t s = 0; s < slots.size(); ++s) {
							IGPUBuffer* buffer = slots[s].source == RenderBufferSlot::Source::Local
								? (local < locals.size() ? locals[local++].get() : nullptr)
								: resolve_global_buffer(slots[s].type_id);

							if (!buffer || !buffer->sdl_buffer()) {
								return false;
							}

							handles[s] = buffer->sdl_buffer();
						}

						if (!slots.empty()) {
							bind_fn(render_pass, 0, handles.data(), static_cast<Uint32>(slots.size()));
						}

						return true;
					};

					auto push_uniforms = [&](const std::vector<RenderUniformSlot>& slots, auto push_fn) -> bool {
						for (size_t s = 0; s < slots.size(); ++s) {
							const auto& slot = slots[s];

							// View: component on the view entity; Global: singleton (lives on the component entity)
							const auto source = slot.source == RenderUniformSlot::Source::View
								? view_entity
								: world.entity(slot.type_id);

							const void* data = source.try_get(slot.type_id);
							const auto* ti   = world.type_info(slot.type_id);

							if (!data || !ti) {
								return false;
							}

							push_fn(cmd, static_cast<Uint32>(s), data, static_cast<Uint32>(ti->size));
						}

						return true;
					};

					auto bind_textures = [&](const std::vector<RenderTextureSlot>& slots, const RenderItem& item, auto bind_fn) {
						if (slots.empty()) {
							return;
						}

						std::array<SDL_GPUTextureSamplerBinding, 8> bindings{};
						assert(slots.size() <= bindings.size());

						for (size_t s = 0; s < slots.size(); ++s) {
							const auto& slot = slots[s];

							SDL_GPUTexture* texture = nullptr;

							if (slot.source == RenderTextureSlot::Source::Item) {
								if (slot.local_index < item.textures.size()) {
									texture = item.textures[slot.local_index];
								}
							}
							else {
								texture = resolve_global_texture(slot.global_id);
							}

							if (!texture) {
								texture = slot.fallback ? slot.fallback : white_texture;
							}

							bindings[s] = SDL_GPUTextureSamplerBinding{
								.texture = texture,
								.sampler = slot.sampler,
							};
						}

						bind_fn(render_pass, 0, bindings.data(), static_cast<Uint32>(slots.size()));
					};

					std::optional<RectI> last_scissor = std::nullopt;

					flecs::entity_t last_pipeline_entity = 0;
					bool pipeline_ready = false;
					bool indexed = false;

					const RenderBufferLayout* layout = nullptr;
					const RenderTextures* last_textures = nullptr;

					for (const auto phase : phases.order) {
						const auto* render_items = view_entity.try_get<RenderItems>(phase);

						if (!render_items) {
							continue;
						}

						SDL_PushGPUDebugGroup(cmd, std::format("phase: {}", world.entity(phase).name().c_str()).c_str());

						// only batch heads draw; tails are skipped by batch_size
						for (size_t i = 0; i < render_items->size(); i += std::max<uint32_t>((*render_items)[i].batch_size, 1)) {
							const auto& item = (*render_items)[i];

							if (item.num_indices == 0 || !item.pipeline_entity || !item.layout_entity) {
								continue;
							}

							if (item.scissor != last_scissor) {
								last_scissor = item.scissor;

								if (last_scissor) {
									auto temp = RectI::clamp(last_scissor.value(), RectI::from_xy_size(viewport_origin.x, viewport_origin.y, viewport_size)).to_sdl_rect();

									SDL_SetGPUScissor(render_pass, &temp);
								}
								else {
									auto temp = SDL_Rect{
										.x = viewport_origin.x,
										.y = viewport_origin.y,
										.w = viewport_size.x,
										.h = viewport_size.y,
									};

									SDL_SetGPUScissor(render_pass, &temp);
								}
							}

							const auto pipeline_changed = item.pipeline_entity != last_pipeline_entity;

							if (pipeline_changed) {
								last_pipeline_entity = item.pipeline_entity;
								last_textures = nullptr;
								pipeline_ready = false;
								layout = nullptr;

								const auto* pipeline = world.entity(item.pipeline_entity).try_get<RenderPipelineDesc>();
								const auto* next_layout = pipeline ? world.entity(pipeline->layout_entity).try_get<RenderBufferLayout>() : nullptr;

								// the SDL pipeline for this view's target formats (created on first use)
								SDL_GPUGraphicsPipeline* gpu_pipeline = pipeline ? pipeline_cache.get(item.pipeline_entity, *pipeline, view->format) : nullptr;

								const LayoutBuffers* layout_buffers = nullptr;

								if (view_buffers && pipeline) {
									const auto found = view_buffers->layout_buffers.find(pipeline->layout_entity);

									if (found != view_buffers->layout_buffers.end()) {
										layout_buffers = &found->second;
									}
								}

								if (!gpu_pipeline || !next_layout || !layout_buffers) {
									continue;
								}

								layout = next_layout;

								SDL_BindGPUGraphicsPipeline(render_pass, gpu_pipeline);

								// geometry: dynamic (slot 0) + layout vertex buffers by slot + indices
								std::array<SDL_GPUBufferBinding, 8> vertex_bindings{};
								Uint32 num_vertex_bindings = 0;
								bool geometry_ok = true;

								if (layout->geometry) {
									auto* vertices = layout_buffers->geometry_vertices.get();

									if (vertices && vertices->sdl_buffer()) {
										vertex_bindings[num_vertex_bindings++] = SDL_GPUBufferBinding{ .buffer = vertices->sdl_buffer() };
									}
									else {
										geometry_ok = false;
									}
								}

								size_t local_vertex = 0;

								for (const auto& slot : layout->vertex_buffers) {
									IGPUBuffer* buffer = slot.source == RenderBufferSlot::Source::Local
										? (local_vertex < layout_buffers->vertex_buffers.size() ? layout_buffers->vertex_buffers[local_vertex++].get() : nullptr)
										: resolve_global_buffer(slot.type_id);

									if (!buffer || !buffer->sdl_buffer() || num_vertex_bindings >= vertex_bindings.size()) {
										geometry_ok = false;
										break;
									}

									vertex_bindings[num_vertex_bindings++] = SDL_GPUBufferBinding{ .buffer = buffer->sdl_buffer() };
								}

								IGPUBuffer* indices = nullptr;
								auto index_element_size = layout->index_element_size;

								if (layout->geometry) {
									indices = layout_buffers->geometry_indices.get();
									index_element_size = world.get<RenderGeometryExtractor>(layout->geometry).index_element_size;
								}
								else if (layout->index_id) {
									indices = resolve_global_buffer(layout->index_id);
								}

								indexed = layout->geometry || layout->index_id;

								if (indexed && (!indices || !indices->sdl_buffer())) {
									geometry_ok = false;
								}

								if (!geometry_ok) {
									continue;
								}

								if (num_vertex_bindings > 0) {
									SDL_BindGPUVertexBuffers(render_pass, 0, vertex_bindings.data(), num_vertex_bindings);
								}

								if (indexed) {
									const SDL_GPUBufferBinding index_binding{ .buffer = indices->sdl_buffer() };
									SDL_BindGPUIndexBuffer(render_pass, &index_binding, index_element_size);
								}

								// storage buffers and uniforms: order = shader slot order
								const bool storage_ok =
									bind_storage(layout->vert_storage, layout_buffers->vert_storage, SDL_BindGPUVertexStorageBuffers) &&
									bind_storage(layout->frag_storage, layout_buffers->frag_storage, SDL_BindGPUFragmentStorageBuffers);

								const bool uniforms_ok =
									push_uniforms(layout->vert_uniforms, SDL_PushGPUVertexUniformData) &&
									push_uniforms(layout->frag_uniforms, SDL_PushGPUFragmentUniformData);

								if (!storage_ok || !uniforms_ok) {
									continue;
								}

								pipeline_ready = true;
							}

							if (!pipeline_ready) {
								continue;
							}

							if (!last_textures || *last_textures != item.textures) {
								bind_textures(layout->vert_textures, item, SDL_BindGPUVertexSamplers);
								bind_textures(layout->frag_textures, item, SDL_BindGPUFragmentSamplers);

								last_textures = &item.textures;
							}

							const auto num_instances = std::max<uint32_t>(item.num_instances, 1);

							if (indexed) {
								SDL_DrawGPUIndexedPrimitives(render_pass, item.num_indices, num_instances, item.first_index, item.vertex_offset, item.first_instance);
							}
							else if (layout->instances_from_vertex_id) {
								// vertex pulling: instance = SV_VertexID / num_indices, so a batch is one
								// draw of num_indices * num_instances vertices starting at the first instance's vertex
								SDL_DrawGPUPrimitives(render_pass,
									item.num_indices * num_instances, 1,
									static_cast<Uint32>(item.vertex_offset) + item.num_indices * item.first_instance, 0);
							}
							else {
								SDL_DrawGPUPrimitives(render_pass, item.num_indices, num_instances, static_cast<Uint32>(item.vertex_offset), item.first_instance);
							}
						}

						SDL_PopGPUDebugGroup(cmd);
					}

					SDL_PopGPUDebugGroup(cmd);
				}

				end_render_pass();
			}
		});

	// ---- Phases::Display ----

	world.system<RenderFrameState>()
		.kind(Phases::Display)
		.each([](RenderFrameState& state) {
			const auto ok = SDL_SubmitGPUCommandBuffer(state.command_buffer);

			if (!ok) {
				spdlog::info(SDL_GetError());
			}

			state.command_buffer = nullptr;
		});

	// ---- Singletons ----

	auto gpu = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, true, nullptr);

	assert(gpu && SDL_GetError());

	world.set<RenderDevice>({ gpu });

	{
		RenderPipelineCache pipeline_cache;
		pipeline_cache.device = gpu;

		world.set(std::move(pipeline_cache));
	}
	world.add<RenderStats>();
	world.add<RenderFrameState>();
	world.add<RenderCandidates>();
	world.add<DirLightUniform>();
	world.add<LightData>();

	auto white_texture = std::make_shared<Texture>(gpu, glm::uvec2{ 1, 1 });

	world.set<GlobalRenderTexture, WhiteTexture>({
		.texture = &white_texture->get_gpu_texture(),
		.owner   = white_texture,
	});

	// global light buffers: filled by the lights system, read by the mesh fragment shader
	create_global_buffer<PhongPointLight>(world, world.id<PhongPointLight>(), gpu, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ);
	create_global_buffer<PhongSpotLight>(world, world.id<PhongSpotLight>(), gpu, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ);
	create_global_buffer<ShadowViewData>(world, world.id<ShadowViewData>(), gpu, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ);

	// shadow atlas: always exists, so the mesh shader's atlas slot is never empty
	{
		ShadowAtlas atlas;

		const auto atlas_create_info = SDL_GPUTextureCreateInfo{
			.type   = SDL_GPU_TEXTURETYPE_2D,
			.format = SHADOW_DEPTH_FORMAT,
			.usage  = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
			.width  = atlas.size,
			.height = atlas.size,
			.layer_count_or_depth = 1,
			.num_levels = 1,
		};

		atlas.texture = SDL_CreateGPUTexture(gpu, &atlas_create_info);

		if (!atlas.texture) {
			spdlog::error("[render]: shadow atlas creation failed: {}", SDL_GetError());
		}

		// pop_back hands out the lowest tile first
		for (auto tile = atlas.tile_count(); tile > 0; --tile) {
			atlas.free_tiles.push_back(tile - 1);
		}

		world.set<GlobalRenderTexture, ShadowAtlasMap>({ .texture = atlas.texture });
		world.set<ShadowAtlas>(std::move(atlas));
	}

	world.add<GlobalRenderTexture, RenderTargetTexture>();
}
