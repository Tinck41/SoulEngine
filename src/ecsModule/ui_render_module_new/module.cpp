#include "module.h"

#include "components.h"
#include "offsets.h"
#include "ecsModule/cameraModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/material.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/render_module/render_data_extractor.h"
#include "ecsModule/text_render_module/module.h"
#include "ecsModule/textModule/module.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/ui_module/module.h"
#include "ecsModule/windowModule/module.h"
#include "font.h"
#include "SDL3_ttf/SDL_ttf.h"

#include <optional>

using namespace se;

namespace {
	flecs::entity_t resolve_shader(flecs::iter& it, int8_t field, size_t i, flecs::entity_t fallback) {
		if (!it.is_set(field)) {
			return fallback;
		}

		const auto& shader = it.field<const Shader>(field)[it.is_self(field) ? i : 0];

		return shader.entity ? shader.entity : fallback;
	}

	std::optional<RectI> resolve_scissor(flecs::iter& it, int8_t field, size_t i) {
		if (!it.is_set(field)) {
			return std::nullopt;
		}

		return static_cast<const RectI&>(it.field<const ClipContent>(field)[i]);
	}
}

UiRenderModule::UiRenderModule(flecs::world& world) {
	world.module<UiRenderModule>();

	world.import<UiModule>();
	world.import<TextRenderModule>();

	text_engine = world.get<TextRenderModule>().engine;

	// ---- Components ----

	world.component<UiRenderer>().add(flecs::Singleton);
	world.component<UiViewUniform>();
	world.component<UiNodeInstanceData>();
	world.component<UiTextGeometry>();
	world.component<ExtractedRenderData<ExtractedNode>>();
	world.component<ExtractedRenderData<ExtractedTextNode>>();

	// every view has its own screen projection for the UI (the View source of UI layouts)
	world.component<RenderView>()
		.add(flecs::With, world.component<UiViewUniform>());

	// ---- Observers ----

	world.observer<Text, TextData>()
		.event(flecs::OnRemove)
		.each([](flecs::entity e, Text& text, TextData& data){
			TTF_DestroyText(data.ttf_data);
			data.size = { 0, 0 };
		});

	// Node and text shaders of the UI; created once the renderer singleton is added.
	//   nodes: ui_2.vert.hlsl builds a quad from SV_VertexID (instance = id / 6, vertex = id % 6), no vertex buffers;
	//   text:  the text pipeline with UiViewUniform instead of ViewUniform.
	world.observer<UiRenderer, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::iter& it, size_t, UiRenderer& renderer, RenderDevice& device) {
			auto world = it.world();

			SDL_GPUSamplerCreateInfo node_sampler_info{};
			auto node_sampler = SDL_CreateGPUSampler(device.gpu, &node_sampler_info);

			auto node_layout = RenderBufferLayout{
				.vert_uniforms = {
					{ .type_id = world.id<UiViewUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.vert_storage = {
					{ .type_id = world.id<UiNodeInstanceData>() },
				},
				.frag_textures = {
					{ .local_index = 0, .sampler = node_sampler },
				},
				.instances_from_vertex_id = true,
			}.items_from<ExtractedNode>();

			auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/ui_2.vert.msl", node_layout);
			auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/ui_2.frag.msl", node_layout);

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

			SDL_GPUGraphicsPipelineCreateInfo node_pipeline_info{
				.vertex_shader = vert_shader,
				.fragment_shader = frag_shader,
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

			auto node_pipeline = SDL_CreateGPUGraphicsPipeline(device.gpu, &node_pipeline_info);

			SDL_ReleaseGPUShader(device.gpu, vert_shader);
			SDL_ReleaseGPUShader(device.gpu, frag_shader);

			auto node_shader          = world.entity("ui_node_shader");
			auto node_pipeline_entity = world.entity(node_shader, "ui_node_pipeline");
			auto node_layout_entity   = world.entity(node_pipeline_entity, "ui_node_layout");

			node_layout_entity.set(node_layout);
			node_pipeline_entity.set<RenderPipeline>({
				.pipeline = node_pipeline,
				.layout_entity = node_layout_entity,
			});
			node_shader.set<PassPipeline, MainPass>({
				.pipeline = node_pipeline_entity,
				.phase = world.id<TransparentUi>(),
			});

			auto text_layout = RenderBufferLayout{
				.vert_uniforms = {
					{ .type_id = world.id<UiViewUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.frag_textures = {
					{ .local_index = 0, .sampler = create_text_sampler(device.gpu) },
				},
				.geometry = world.id<UiTextGeometry>(),
			}.items_from<ExtractedTextNode>();

			auto text_shader          = world.entity("ui_text_shader");
			auto text_pipeline_entity = world.entity(text_shader, "ui_text_pipeline");
			auto text_layout_entity   = world.entity(text_pipeline_entity, "ui_text_layout");

			text_layout_entity.set(text_layout);
			text_pipeline_entity.set<RenderPipeline>({
				.pipeline = create_text_pipeline(world, text_layout),
				.layout_entity = text_layout_entity,
			});
			text_shader.set<PassPipeline, MainPass>({
				.pipeline = text_pipeline_entity,
				.phase = world.id<TransparentUi>(),
			});

			renderer.node_shader = node_shader;
			renderer.text_shader = text_shader;
		});

	// ---- Phases::Update ----

	world.system<Node, SizeStrategy, Text, TextComputed, TextData, TextFont>("init text node")
		.with<InitText>()
		.kind(Phases::Update)
		.each([&](flecs::entity entity, Node& node, SizeStrategy& size_strategy, Text& text, TextComputed& computed, TextData& data, TextFont& font){
			if (!font.handle) {
				return;
			}

			const auto actual_text = [&] {
				if (!computed.computed_text.empty()) {
					return computed.computed_text;
				}

				return static_cast<std::string>(text);
			}();

			const auto calculate_min_size = [&] {
				size_t word_begin_index = 0;

				for (size_t i = 0; i < actual_text.size(); ++i) {
					if (actual_text[i] != ' ' && actual_text[i] != '\n'&& i != actual_text.size() - 1) {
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
				data.ttf_data = TTF_CreateText(text_engine, *font.handle, actual_text.c_str(), actual_text.size());

				calculate_min_size();
			}
			else {
				TTF_SetTextString(data.ttf_data, actual_text.c_str(), actual_text.size());

				calculate_min_size();
			}

			TTF_GetStringSize(font.handle->get_resource(), text.c_str(), text.length(), &data.size.x, &data.size.y);

			data.size = glm::vec2(data.size) * font.font_scale;
			data.alignment_offset = computed.alignment_offset;
			size_strategy.x = Grow{ .min = data.min_width };
			size_strategy.y = Grow{ .min = data.size.y };

			entity.remove<InitText>();
		});

	// ---- Phases::PostUpdate ----

	// Node and text data live for one frame; several collect systems append to the same array.
	world.system<ExtractedRenderData<ExtractedNode>, ExtractedRenderData<ExtractedTextNode>>("clear extracted ui")
		.term_at(0).src<ExtractedRenderData<ExtractedNode>>()
		.term_at(1).src<ExtractedRenderData<ExtractedTextNode>>()
		.kind(Phases::PostUpdate)
		.each([](ExtractedRenderData<ExtractedNode>& nodes, ExtractedRenderData<ExtractedTextNode>& texts) {
			nodes.data.clear();
			texts.data.clear();
		});

	// ---- Phases::CollectRenderData ----

	// Node backgrounds
	world.system<const Node, const NodeIndex, const BackgroundColor, const GlobalTransform, const BorderColor*, const ClipContent*, const Shader*>("collect ui color nodes")
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto default_shader = world.get<UiRenderer>().node_shader;
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedNode>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			while (it.next()) {
				const auto node_field      = it.field<const Node>(0);
				const auto index_field     = it.field<const NodeIndex>(1);
				const auto color_field     = it.field<const BackgroundColor>(2);
				const auto transform_field = it.field<const GlobalTransform>(3);

				for (auto i : it) {
					const auto& node = node_field[i];

					if (node.size.x == 0.f || node.size.y == 0.f) {
						continue;
					}

					const auto& transform = transform_field[i];
					const auto entity_id  = it.entity(i).id();

					glm::vec4 border_color{ 0.f };

					if (it.is_set(4)) {
						border_color = it.field<const BorderColor>(4)[i]; // copy-initialization: goes through Color::operator glm::vec4
					}

					candidates.push_back(RenderItem{
						.entity          = entity_id,
						.shader_entity   = resolve_shader(it, 6, i, default_shader),
						.extracted_index = extracted.size(),
						.sort_value      = static_cast<float>(index_field[i].dfs) + node_offsets::BACKGROUND_COLOR,
						.scissor         = resolve_scissor(it, 5, i),
						.textures        = { nullptr },
						.num_indices     = 6,
					});

					extracted.push_back(ExtractedNode{
						.entity        = entity_id,
						.translation   = glm::vec2(transform.translation),
						.rotation      = transform.rotation.x,
						.size          = node.size,
						.color         = color_field[i],
						.border_color  = border_color,
						.border_radius = node.border_radius,
						.border_width  = node.border_width,
						.textured      = false,
					});
				}
			}
		});

	// Images
	world.system<const Node, const NodeIndex, const Image, const GlobalTransform, const ClipContent*, const Shader*>("collect ui image nodes")
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto default_shader = world.get<UiRenderer>().node_shader;
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedNode>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			while (it.next()) {
				const auto index_field     = it.field<const NodeIndex>(1);
				const auto image_field     = it.field<const Image>(2);
				const auto transform_field = it.field<const GlobalTransform>(3);

				for (auto i : it) {
					const auto& image = image_field[i];

					if (!image.texture) {
						continue;
					}

					const auto& transform = transform_field[i];
					const auto entity_id  = it.entity(i).id();

					const auto size = [&] {
						if (image.texture_atlas) {
							const auto& atlas = image.texture_atlas.value();
							const auto& rect  = atlas.rects[atlas.current_index];

							return glm::vec2{ rect.w, rect.h };
						}

						return image.texture->get_size();
					}();

					candidates.push_back(RenderItem{
						.entity          = entity_id,
						.shader_entity   = resolve_shader(it, 5, i, default_shader),
						.extracted_index = extracted.size(),
						.sort_value      = static_cast<float>(index_field[i].dfs) + node_offsets::IMAGE,
						.scissor         = resolve_scissor(it, 4, i),
						.textures        = { &image.texture->get_gpu_texture() },
						.num_indices     = 6,
					});

					extracted.push_back(ExtractedNode{
						.entity      = entity_id,
						.translation = glm::vec2(transform.translation),
						.rotation    = transform.rotation.x,
						.size        = size,
						.color       = image.color,
						.textured    = true,
					});
				}
			}
		});

	// Text: one item per group of draw sequences sharing an atlas (plus a separate item for the shadow).
	// Geometry is built during extraction, so the items are never merged (batchable = false).
	world.system<const Node, const NodeIndex, const TextFont, const TextColor, const TextData, const GlobalTransform, const TextOutline*, const TextShadow*, const ClipContent*, const Shader*>("collect ui text nodes")
		.with<Text>()
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto default_shader = world.get<UiRenderer>().text_shader;
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedTextNode>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			while (it.next()) {
				const auto node_field      = it.field<const Node>(0);
				const auto index_field     = it.field<const NodeIndex>(1);
				const auto font_field      = it.field<const TextFont>(2);
				const auto color_field     = it.field<const TextColor>(3);
				const auto data_field      = it.field<const TextData>(4);
				const auto transform_field = it.field<const GlobalTransform>(5);

				const bool outline_set = it.is_set(6);
				const bool shadow_set  = it.is_set(7);
				const bool clip_set    = it.is_set(8);
				const bool shader_set  = it.is_set(9);
				const bool shader_self = shader_set && it.is_self(9);

				for (auto i : it) {
					const auto& node = node_field[i];
					const auto& data = data_field[i];

					if (!node.display || !data.ttf_data) {
						continue;
					}

					flecs::entity_t shader_entity = default_shader;

					if (shader_set) {
						const auto& shader = it.field<const Shader>(9)[shader_self ? i : 0];

						if (shader.entity) {
							shader_entity = shader.entity;
						}
					}

					const auto& font      = font_field[i];
					const auto& transform = transform_field[i];
					const auto dfs        = static_cast<float>(index_field[i].dfs);

					const std::optional<RectI> scissor = clip_set
						? std::optional<RectI>(static_cast<const RectI&>(it.field<const ClipContent>(8)[i]))
						: std::nullopt;

					float outline_width = 0.f;
					Color outline_color = TRANSPARENT;

					if (outline_set) {
						const auto& outline = it.field<const TextOutline>(6)[i];

						outline_width = outline.width;
						outline_color = outline.color;
					}

					const auto entity_id   = it.entity(i).id();
					const auto translation = glm::vec2(transform.translation) + data.alignment_offset;

					auto push = [&](const TTF_GPUAtlasDrawSequence* seq, float sort_offset, glm::vec2 position, const Color& color, float width, const Color& outline) {
						candidates.push_back(RenderItem{
							.entity          = entity_id,
							.shader_entity   = shader_entity,
							.extracted_index = extracted.size(),
							.sort_value      = dfs + sort_offset,
							.scissor         = scissor,
							.textures        = { seq->atlas_texture },
							.batchable       = false,
						});

						extracted.push_back(ExtractedTextNode{
							.entity        = entity_id,
							.translation   = position,
							.scale         = glm::vec2(transform.scale),
							.font_scale    = font.font_scale,
							.color         = color,
							.outline_width = width,
							.outline_color = outline,
							.seq           = seq,
						});
					};

					for_each_text_atlas_group(TTF_GetGPUTextDrawData(data.ttf_data), [&](const TTF_GPUAtlasDrawSequence* seq) {
						if (shadow_set) {
							const auto& shadow = it.field<const TextShadow>(7)[i];

							push(seq, node_offsets::TEXT_SHADOW, translation + shadow.shift, shadow.color, 0.f, TRANSPARENT);
						}

						push(seq, node_offsets::TEXT, translation, color_field[i], outline_width, outline_color);
					});
				}
			}
		});

	// ---- Phases::PrepareRenderData ----

	world.system<const Camera, UiViewUniform>("ui view uniform")
		.kind(Phases::PrepareRenderData)
		.each([](const Camera& camera, UiViewUniform& uniform) {
			uniform.view_proj = camera.projection;
		});

	// ---- Singletons ----

	world.set<RenderDataExtractor, UiNodeInstanceData>(RenderDataExtractor::make<ExtractedNode>(
		[](const ExtractedNode& node) {
			return UiVertexNew{
				.position      = glm::vec3(node.translation, 0.f),
				.rotation      = node.rotation,
				.scale         = node.size,
				.tex_pos       = glm::vec2(0.f),
				.tex_size      = glm::vec2(1.f),
				.color         = node.color,
				.border_color  = node.border_color,
				.border_width  = node.border_width,
				.border_radius = node.border_radius,
				.flags         = static_cast<std::uint32_t>(node.textured ? UiNodeShaderFlags::Textured : UiNodeShaderFlags::None),
			};
		}
	));

	world.set<RenderGeometryExtractor, UiTextGeometry>(RenderGeometryExtractor::make<ExtractedTextNode, TextVertex, std::uint32_t>(
		[](GPUBuffer<TextVertex>& vertices, GPUBuffer<std::uint32_t>& indices, const ExtractedTextNode& text) {
			append_text_glyphs(vertices, indices, text.seq, text.translation, text.scale, text.font_scale,
				text.color, text.outline_width, text.outline_color);
		}
	));

	world.add<ExtractedRenderData<ExtractedNode>>();
	world.add<ExtractedRenderData<ExtractedTextNode>>();
	world.add<UiRenderer>();
}
