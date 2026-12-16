#include "module.h"

#include "ecsModule/cameraModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/default_uniform.h"
#include "ecsModule/render_module/material.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/render_module/render_data_extractor.h"
#include "ecsModule/spriteModule/module.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/windowModule/module.h"
#include "spdlog/spdlog.h"
#include "utils/sdl.h"

#include <array>

using namespace se;

SpriteRenderModule::SpriteRenderModule(flecs::world& world) {
	world.module<SpriteRenderModule>();

	world.import<RenderModule>();

	// ---- Components ----

	world.component<CirlceUniform>()
		.member(&CirlceUniform::radius, "radius")
		.member(&CirlceUniform::softness, "softness")
		.member(&CirlceUniform::center, "center");

	world.component<SpriteRenderer>().add(flecs::Singleton);
	world.component<SpriteInstanceData>();
	world.component<SpriteQuadIndices>();
	world.component<ExtractedRenderData<ExtractedSprite>>();

	// ---- Observers ----

	// Shader, pipeline and layout of sprites: quad instances through a vertex buffer with input_rate INSTANCE
	// (sprite_batch.vert.hlsl), a shared quad index buffer, one texture per batch.
	// Created once the renderer singleton is added.
	world.observer<SpriteRenderer, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::iter& it, size_t, SpriteRenderer& renderer, RenderDevice& device) {
			auto world = it.world();

			SDL_GPUSamplerCreateInfo sampler_create_info{};
			auto sampler = SDL_CreateGPUSampler(device.gpu, &sampler_create_info);

			auto layout = RenderBufferLayout{
				.vert_uniforms = {
					{ .type_id = world.id<View2dUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.frag_textures = {
					{ .local_index = 0, .sampler = sampler },
				},
				.vertex_buffers = {
					{ .type_id = world.id<SpriteInstanceData>() }, // Local: one SpriteInstance per item
				},
				.index_id = world.id<SpriteQuadIndices>(),
				.index_element_size = SDL_GPU_INDEXELEMENTSIZE_16BIT,
			}.items_from<ExtractedSprite>();

			auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/sprite_batch.vert.msl", layout);
			auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/sprite_batch.frag.msl", layout);

			SDL_GPUColorTargetDescription color_target_description{
				.format = SDL_GetGPUSwapchainTextureFormat(device.gpu, world.get<WindowModule>().main_window),
				.blend_state = {
					.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
					.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
					.color_blend_op = SDL_GPU_BLENDOP_ADD,
					.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
					.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
					.alpha_blend_op = SDL_GPU_BLENDOP_ADD,
					.enable_blend = true,
				}
			};

			std::array<SDL_GPUVertexAttribute, 6> vertex_attrs{
				SDL_GPUVertexAttribute{ .location = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(SpriteInstance, translation) },
				SDL_GPUVertexAttribute{ .location = 1, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(SpriteInstance, rotation) },
				SDL_GPUVertexAttribute{ .location = 2, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(SpriteInstance, scale) },
				SDL_GPUVertexAttribute{ .location = 3, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(SpriteInstance, color) },
				SDL_GPUVertexAttribute{ .location = 4, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(SpriteInstance, uv) },
				SDL_GPUVertexAttribute{ .location = 5, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(SpriteInstance, size) },
			};

			SDL_GPUVertexBufferDescription vertex_buffer_description{
				.slot = 0,
				.pitch = sizeof(SpriteInstance),
				.input_rate = SDL_GPU_VERTEXINPUTRATE_INSTANCE,
			};

			SDL_GPUGraphicsPipelineCreateInfo pipeline_create_info{
				.vertex_shader = vert_shader,
				.fragment_shader = frag_shader,
				.vertex_input_state = {
					.vertex_buffer_descriptions = &vertex_buffer_description,
					.num_vertex_buffers = 1,
					.vertex_attributes = vertex_attrs.data(),
					.num_vertex_attributes = static_cast<Uint32>(vertex_attrs.size()),
				},
				.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
				.depth_stencil_state = {
					.compare_op = SDL_GPU_COMPAREOP_LESS,
					.enable_depth_test = false,
					.enable_depth_write = false,
				},
				.target_info = {
					.color_target_descriptions = &color_target_description,
					.num_color_targets = 1,
					.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
					.has_depth_stencil_target = true,
				}
			};

			auto pipeline = SDL_CreateGPUGraphicsPipeline(device.gpu, &pipeline_create_info);

			SDL_ReleaseGPUShader(device.gpu, vert_shader);
			SDL_ReleaseGPUShader(device.gpu, frag_shader);

			auto shader_entity   = world.entity("sprite_shader");
			auto pipeline_entity = world.entity(shader_entity, "sprite_pipeline");
			auto layout_entity   = world.entity(pipeline_entity, "sprite_layout");

			layout_entity.set(layout);
			pipeline_entity.set<RenderPipeline>({
				.pipeline = pipeline,
				.layout_entity = layout_entity,
			});
			shader_entity.set<PassPipeline, MainPass>({
				.pipeline = pipeline_entity,
				.phase = world.id<Transparent2d>(),
			});

			// shared quad index buffer (the shader builds quad vertices from SV_VertexID); uploaded by render_module
			const std::array<std::uint16_t, 6> quad_indices{ 0, 1, 2, 2, 1, 3 };

			create_global_buffer<std::uint16_t>(world, world.id<SpriteQuadIndices>(), device.gpu, SDL_GPU_BUFFERUSAGE_INDEX)
				.append(quad_indices);

			renderer.shader_entity = shader_entity;
		});

	// ---- Phases::CollectRenderData ----

	// Collection: one pass over sprites per frame; distribution to views, batching and upload happen in render_module.
	world.system<const Sprite, const GlobalTransform, const Visible2d*, const Shader*>()
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto& renderer = world.get<SpriteRenderer>();
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedSprite>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			extracted.clear();

			while (it.next()) {
				const auto sprite_field    = it.field<const Sprite>(0);
				const auto transform_field = it.field<const GlobalTransform>(1);

				const bool sprite_self  = it.is_self(0);
				const bool visible_set  = it.is_set(2);
				const bool shader_set   = it.is_set(3);
				const bool shader_self  = shader_set && it.is_self(3);

				for (auto i : it) {
					const auto& sprite    = sprite_field[sprite_self ? i : 0];
					const auto& transform = transform_field[i];

					if (!sprite.texture) {
						continue;
					}

					if (visible_set && !it.field<const Visible2d>(2)[i].value) {
						continue;
					}

					flecs::entity_t shader_entity = renderer.shader_entity;

					if (shader_set) {
						const auto& shader = it.field<const Shader>(3)[shader_self ? i : 0];

						if (shader.entity) {
							shader_entity = shader.entity;
						}
					}

					const auto texture_size = sprite.texture->get_size();

					const auto [uv, size] = [&] {
						if (sprite.texture_atlas) {
							const auto& atlas = sprite.texture_atlas.value();
							const auto& rect  = atlas.rects[atlas.current_index];

							return std::pair{ glm::vec2{ rect.x, rect.y }, glm::vec2{ rect.w, rect.h } };
						}

						return std::pair{ glm::vec2{ 0.f, 0.f }, texture_size };
					}();

					const auto entity_id = it.entity(i).id();

					candidates.push_back(RenderItem{
						.entity          = entity_id,
						.shader_entity   = shader_entity,
						.extracted_index = extracted.size(),
						.sort_value      = transform.translation.z,
						.textures        = { &sprite.texture->get_gpu_texture() },
						.num_indices     = 6,
					});

					extracted.push_back(ExtractedSprite{
						.entity       = entity_id,
						.translation  = glm::vec2(transform.translation),
						.rotation     = transform.rotation,
						.scale        = glm::vec2(transform.scale),
						.color        = sprite.color,
						.size         = size,
						.uv           = uv,
						.texture_size = texture_size,
					});
				}
			}
		});

	// ---- Singletons ----

	world.set<RenderDataExtractor, SpriteInstanceData>(RenderDataExtractor::make<ExtractedSprite>(
		[](const ExtractedSprite& sprite) {
			return SpriteInstance{
				.translation = glm::vec4(sprite.translation, 0.f, 0.f),
				.rotation    = glm::vec4(sprite.rotation, 0.f),
				.scale       = glm::vec4(sprite.scale * sprite.size, 0.f, 0.f),
				.color       = sprite.color,
				.uv          = sprite.uv / sprite.texture_size,
				.size        = sprite.size / sprite.texture_size,
			};
		}
	));

	world.add<ExtractedRenderData<ExtractedSprite>>();
	world.add<SpriteRenderer>();
}
