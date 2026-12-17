#include "module.h"

#include "components.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/render_module/render_data_extractor.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/windowModule/module.h"

using namespace se;

CubemapModule::CubemapModule(flecs::world& world) {
	world.module<CubemapModule>();

	world.import<TransformModule>();
	world.import<RenderModule>();

	world.component<SkyboxRenderer>()
		.add(flecs::Singleton);
	world.component<ExtractedRenderData<ExtractedSkybox>>();
	world.component<SkyboxCubemap>();

	world.observer<SkyboxRenderer, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::iter& it, size_t, SkyboxRenderer& renderer, RenderDevice& device) {
			auto world = it.world();

			SDL_GPUSamplerCreateInfo sampler_create_info{
				.min_filter = SDL_GPU_FILTER_LINEAR,
				.mag_filter = SDL_GPU_FILTER_LINEAR,
				.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR,

				.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
				.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
				.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
			};
			auto sampler = SDL_CreateGPUSampler(device.gpu, &sampler_create_info);

			auto layout = RenderBufferLayout{
				.vert_uniforms = {
					{ .type_id = world.id<ViewUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.frag_textures = {
					{ .local_index = 0, .sampler = sampler },
				},
			}.items_from<ExtractedSkybox>();

			auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/skybox.vert.msl", layout);
			auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/skybox.frag.msl", layout);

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

			SDL_GPUGraphicsPipelineCreateInfo pipeline_create_info{
				.vertex_shader = vert_shader,
				.fragment_shader = frag_shader,
				.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
				.depth_stencil_state = {
					.compare_op = SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
					.enable_depth_test = true,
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

			auto shader_entity   = world.entity("skybox_shader");
			auto pipeline_entity = world.entity(shader_entity, "skybox_pipeline");
			auto layout_entity   = world.entity(pipeline_entity, "skybox_layout");

			layout_entity.set(layout);
			pipeline_entity.set<RenderPipeline>({
				.pipeline = pipeline,
				.layout_entity = layout_entity,
			});
			shader_entity.set<PassPipeline, MainPass>({
				.pipeline = pipeline_entity,
				.phase = world.id<Skybox>(),
			});

			renderer.shader_entity = shader_entity;
		});

	world.system<const SkyboxCubemap>()
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto& renderer = world.get<SkyboxRenderer>();
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedSkybox>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			extracted.clear();

			while (it.next()) {
				const auto skybox_field = it.field<const SkyboxCubemap>(0);

				for (auto i : it) {
					const auto entity_id = it.entity(i).id();

					const auto& skybox = skybox_field[i];

					candidates.push_back(RenderItem{
						.entity          = entity_id,
						.shader_entity   = renderer.shader_entity,
						.extracted_index = extracted.size(),
						.textures        = { &skybox.texture->get_gpu_texture() },
						.num_indices     = 36,
					});

					extracted.push_back(ExtractedSkybox{
						.entity = entity_id,
					});
				}
			}
		});

	// ---- Singletons ----

	world.add<ExtractedRenderData<ExtractedSkybox>>();
	world.add<SkyboxRenderer>();
}
