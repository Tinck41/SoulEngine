#include "module.h"

#include "ecsModule/cameraModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/default_uniform.h"
#include "ecsModule/render_module/material.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/render_module/render_data_extractor.h"
#include "ecsModule/textModule/module.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/windowModule/module.h"
#include "font.h"
#include "text_vertex.h"
#include "utils/sdl.h"
#include "SDL3_ttf/SDL_ttf.h"

#include <array>

using namespace se;

void se::append_text_glyphs(
	GPUBuffer<TextVertex>& vertices,
	GPUBuffer<std::uint32_t>& indices,
	const TTF_GPUAtlasDrawSequence* seq,
	glm::vec2 translation,
	glm::vec2 scale,
	float font_scale,
	const Color& color,
	float outline_width,
	const Color& outline_color
) {
	if (!seq) {
		return;
	}

	const auto* atlas = seq->atlas_texture;

	std::uint32_t base_vertex = 0;

	for (; seq && seq->atlas_texture == atlas; seq = seq->next) {
		for (int j = 0; j < seq->num_vertices; ++j) {
			const auto pos = seq->xy[j];
			const auto uv  = seq->uv[j];

			vertices.push_back(TextVertex{
				.position{ translation + glm::vec2{ pos.x, -pos.y } * scale * font_scale, 0.f },
				.color = color,
				.uv{ uv.x, uv.y },
				.outline_width = outline_width,
				.outline_color = outline_color,
			});
		}

		for (int j = 0; j < seq->num_indices; ++j) {
			indices.push_back(base_vertex + static_cast<std::uint32_t>(seq->indices[j]));
		}

		base_vertex += static_cast<std::uint32_t>(seq->num_vertices);
	}
}

// Text pipeline (text.vert + text_sdf.frag) built for the given layout: one uniform with the
// projection (b0) and one atlas texture with a sampler. Target: swapchain color and D16 without
// depth test (drawn in the same render pass as the scene with depth).
SDL_GPUGraphicsPipeline* se::create_text_pipeline(flecs::world& world, const RenderBufferLayout& layout) {
	const auto& device = world.get<RenderDevice>();

	auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/text.vert.msl", layout);
	auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/text_sdf.frag.msl", layout);

	SDL_GPUColorTargetDescription color_target_description = {
		.format = SDL_GetGPUSwapchainTextureFormat(device.gpu, world.get<WindowModule>().main_window),
		.blend_state = {
			.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
			.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
			.color_blend_op = SDL_GPU_BLENDOP_ADD,
			.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA,
			.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_DST_ALPHA,
			.alpha_blend_op = SDL_GPU_BLENDOP_ADD,
			.color_write_mask = 0xF,
			.enable_blend = true,
		}
	};

	std::array<SDL_GPUVertexAttribute, 5> vertex_attributes = {
		SDL_GPUVertexAttribute{ .location = 0, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, .offset = offsetof(TextVertex, position) },
		SDL_GPUVertexAttribute{ .location = 1, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(TextVertex, color) },
		SDL_GPUVertexAttribute{ .location = 2, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2, .offset = offsetof(TextVertex, uv) },
		SDL_GPUVertexAttribute{ .location = 3, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT,  .offset = offsetof(TextVertex, outline_width) },
		SDL_GPUVertexAttribute{ .location = 4, .buffer_slot = 0, .format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, .offset = offsetof(TextVertex, outline_color) },
	};

	SDL_GPUVertexBufferDescription vertex_buffer_description = {
		.slot = 0,
		.pitch = sizeof(TextVertex),
		.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX,
		.instance_step_rate = 0,
	};

	SDL_GPUGraphicsPipelineCreateInfo pipeline_create_info = {
		.vertex_shader = vert_shader,
		.fragment_shader = frag_shader,
		.vertex_input_state = {
			.vertex_buffer_descriptions = &vertex_buffer_description,
			.num_vertex_buffers = 1,
			.vertex_attributes = vertex_attributes.data(),
			.num_vertex_attributes = static_cast<Uint32>(vertex_attributes.size()),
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
		},
	};

	auto pipeline = SDL_CreateGPUGraphicsPipeline(device.gpu, &pipeline_create_info);

	SDL_ReleaseGPUShader(device.gpu, vert_shader);
	SDL_ReleaseGPUShader(device.gpu, frag_shader);

	return pipeline;
}

SDL_GPUSampler* se::create_text_sampler(SDL_GPUDevice* gpu) {
	SDL_GPUSamplerCreateInfo sampler_info = {
		.min_filter = SDL_GPU_FILTER_LINEAR,
		.mag_filter = SDL_GPU_FILTER_LINEAR,
		.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR,
		.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
		.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
		.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE
	};

	return SDL_CreateGPUSampler(gpu, &sampler_info);
}

TextRenderModule::TextRenderModule(flecs::world& world) {
	world.module<TextRenderModule>();

	world.import<RenderModule>();

	// ---- Components ----

	world.component<TextRenderer>().add(flecs::Singleton);
	world.component<Text2dGeometry>();
	world.component<ExtractedRenderData<ExtractedText2d>>();

	// ---- Observers ----

	world.observer<Text2d, TextData>()
		.event(flecs::OnRemove)
		.each([](flecs::entity e, Text2d& text, TextData& data){
			TTF_DestroyText(data.ttf_data);
			data.size = { 0, 0 };
		});

	// Shader, pipeline and layout of 2D text; created once the renderer singleton is added.
	world.observer<TextRenderer, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::iter& it, size_t, TextRenderer& renderer, RenderDevice& device) {
			auto world = it.world();

			auto layout = RenderBufferLayout{
				.vert_uniforms = {
					{ .type_id = world.id<View2dUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.frag_textures = {
					{ .local_index = 0, .sampler = create_text_sampler(device.gpu) },
				},
				.geometry = world.id<Text2dGeometry>(),
			}.items_from<ExtractedText2d>();

			auto shader_entity   = world.entity("text2d_shader");
			auto pipeline_entity = world.entity(shader_entity, "text2d_pipeline");
			auto layout_entity   = world.entity(pipeline_entity, "text2d_layout");

			layout_entity.set(layout);
			pipeline_entity.set<RenderPipeline>({
				.pipeline = create_text_pipeline(world, layout),
				.layout_entity = layout_entity,
			});
			shader_entity.set<PassPipeline, MainPass>({
				.pipeline = pipeline_entity,
				.phase = world.id<Transparent2d>(),
			});

			renderer.shader_entity = shader_entity;
		});

	// ---- Phases::Update ----

	world.system<Text2d, TextComputed, TextFont, TextData>("init text 2d")
		.with<InitText>()
		.kind(Phases::Update)
		.each([&](flecs::entity entity, Text2d& text, TextComputed& computed, TextFont& font, TextData& data) {
			if (!font.handle) {
				return;
			}

			const auto actual_text = [&] {
				if (!computed.computed_text.empty()) {
					return computed.computed_text;
				}

				return static_cast<std::string>(text);
			}();

			const auto calculate_min_size = [&]() {
				size_t word_begin_index = 0;

				for (size_t i = 0; i < actual_text.size(); ++i) {
					if (actual_text[i] != ' ' || actual_text[i] != '\n') {
						continue;
					}

					int width;

					TTF_GetStringSize(font.handle->get_resource(), actual_text.c_str() + word_begin_index, i - word_begin_index, &width, nullptr);

					data.min_width = std::max(data.min_width, static_cast<float>(width));
					word_begin_index = i;
				}

				data.min_width *= font.font_scale;
			};

			if (!data.ttf_data) {
				data.ttf_data = TTF_CreateText(engine, *font.handle, text.c_str(), text.size());
				calculate_min_size();
			}
			else {
				TTF_SetTextString(data.ttf_data, text.c_str(), text.size());
				calculate_min_size();
			}

			TTF_GetTextSize(data.ttf_data, &data.size.x, &data.size.y);

			data.size = glm::vec2(data.size) * font.font_scale;

			entity.remove<InitText>();
		});

	// ---- Phases::CollectRenderData ----

	// Collection: one item per group of draw sequences sharing an atlas. Geometry is built
	// during extraction, so the items are never merged (batchable = false).
	world.system<const Text2d, const TextFont, const TextColor, const TextData, const GlobalTransform, const TextOutline*, const Visible2d*, const Shader*>()
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto& renderer = world.get<TextRenderer>();
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedText2d>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			extracted.clear();

			while (it.next()) {
				const auto font_field      = it.field<const TextFont>(1);
				const auto color_field     = it.field<const TextColor>(2);
				const auto data_field      = it.field<const TextData>(3);
				const auto transform_field = it.field<const GlobalTransform>(4);

				const bool outline_set = it.is_set(5);
				const bool visible_set = it.is_set(6);
				const bool shader_set  = it.is_set(7);
				const bool shader_self = shader_set && it.is_self(7);

				for (auto i : it) {
					const auto& data = data_field[i];

					if (!data.ttf_data) {
						continue;
					}

					if (visible_set && !it.field<const Visible2d>(6)[i].value) {
						continue;
					}

					flecs::entity_t shader_entity = renderer.shader_entity;

					if (shader_set) {
						const auto& shader = it.field<const Shader>(7)[shader_self ? i : 0];

						if (shader.entity) {
							shader_entity = shader.entity;
						}
					}

					const auto& font      = font_field[i];
					const auto& transform = transform_field[i];

					float outline_width = 0.f;
					Color outline_color = TRANSPARENT;

					if (outline_set) {
						const auto& outline = it.field<const TextOutline>(5)[i];

						outline_width = outline.width;
						outline_color = outline.color;
					}

					const auto entity_id = it.entity(i).id();

					for_each_text_atlas_group(TTF_GetGPUTextDrawData(data.ttf_data), [&](const TTF_GPUAtlasDrawSequence* seq) {
						candidates.push_back(RenderItem{
							.entity          = entity_id,
							.shader_entity   = shader_entity,
							.extracted_index = extracted.size(),
							.sort_value      = transform.translation.z,
							.textures        = { seq->atlas_texture },
							.batchable       = false,
						});

						extracted.push_back(ExtractedText2d{
							.entity        = entity_id,
							.translation   = glm::vec2(transform.translation),
							.scale         = glm::vec2(transform.scale),
							.font_scale    = font.font_scale,
							.color         = color_field[i],
							.outline_width = outline_width,
							.outline_color = outline_color,
							.seq           = seq,
						});
					});
				}
			}
		});

	// ---- Singletons ----

	engine = TTF_CreateGPUTextEngine(world.get<RenderDevice>().gpu);

	world.set<RenderGeometryExtractor, Text2dGeometry>(RenderGeometryExtractor::make<ExtractedText2d, TextVertex, std::uint32_t>(
		[](GPUBuffer<TextVertex>& vertices, GPUBuffer<std::uint32_t>& indices, const ExtractedText2d& text) {
			append_text_glyphs(vertices, indices, text.seq, text.translation, text.scale, text.font_scale,
				text.color, text.outline_width, text.outline_color);
		}
	));

	world.add<ExtractedRenderData<ExtractedText2d>>();
	world.add<TextRenderer>();
}

TextRenderModule::~TextRenderModule() {
	TTF_DestroyGPUTextEngine(engine);
}
