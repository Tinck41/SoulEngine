#include "module.h"

#include "render_data_extractor.h"
#include "debug/profiler.h"
#include "ecsModule/cameraModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/default_uniform.h"
#include "ecsModule/render_module/light_uniform.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/windowModule/components.h"
#include "ext/matrix_clip_space.hpp"
#include "ext/matrix_transform.hpp"
#include "render_phase.h"
#include "material.h"
#include "spdlog/spdlog.h"
#include "utils/sdl.h"
#include "utils/visit.h"

#include <algorithm>
#include <format>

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

RenderModule::RenderModule(flecs::world& world) {
	world.module<RenderModule>();

	world.import<CameraModule>();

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
		.member(&PointLight::quadratic, "quadratic");

	world.component<SpotLight>()
		.member(&SpotLight::direction, "direction")
		.member(&SpotLight::ambient, "ambient")
		.member(&SpotLight::diffuse, "diffuse")
		.member(&SpotLight::specular, "specular")
		.member(&SpotLight::cut_off_angle, "cut_off_angle")
		.member(&SpotLight::outer_cut_off_angle, "outer_cut_off_angle")
		.member(&SpotLight::linear, "linear")
		.member(&SpotLight::constant, "constant")
		.member(&SpotLight::quadratic, "quadratic");

	world.component<PhongMaterial>()
		.member(&PhongMaterial::shininess, "shininess")
		.add(flecs::OnInstantiate, flecs::Inherit);

	world.component<RenderPipeline>()
		.add(flecs::OnInstantiate, flecs::Inherit);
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

	world.component<RenderPass>();
	world.component<MainPass>()
		.add(flecs::With, world.component<RenderPass>());
	world.component<ShadowPass>()
		.add(flecs::With, world.component<RenderPass>());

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

	world.observer<RenderDevice>()
		.event(flecs::OnSet)
		.each([&world](RenderDevice& render_device) {
			world.each([&render_device](Window& window) {
				assert(SDL_ClaimWindowForGPUDevice(render_device.gpu, window.handle) && SDL_GetError());

				SDL_GPUPresentMode presentMode = SDL_GPU_PRESENTMODE_MAILBOX;
				// TODO
				//if (SDL_WindowSupportsGPUPresentMode(render_device.gpu, window.handle, SDL_GPU_PRESENTMODE_IMMEDIATE)) {
				//	presentMode = SDL_GPU_PRESENTMODE_IMMEDIATE;
				//}
				//else if (SDL_WindowSupportsGPUPresentMode(render_device.gpu, window.handle, SDL_GPU_PRESENTMODE_MAILBOX)) {
				//	presentMode = SDL_GPU_PRESENTMODE_MAILBOX;
				//}

				SDL_SetGPUSwapchainParameters(render_device.gpu, window.handle, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode);
			});
		});

	world.observer<Camera>()
		.without<RenderView>()
		.event(flecs::OnAdd)
		.each([](flecs::entity entity, Camera& camera) {
			entity.add<RenderView>();
			entity.add<ViewOf, MainPass>();
		});

	world.observer<RenderView, RenderDevice>()
		.with<DirLight>().filter()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::entity entity, RenderView& view, RenderDevice& device) {
			auto depth_texture_create_info = SDL_GPUTextureCreateInfo{
				.format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
				.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER,
				.width = static_cast<Uint32>(1024),
				.height = static_cast<Uint32>(1024),
				.layer_count_or_depth = 1,
				.num_levels = 1,
			};

			view.depth_texture = SDL_CreateGPUTexture(device.gpu, &depth_texture_create_info);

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

	auto point_light_q = world.query<PointLight, GlobalTransform>();
	auto spot_light_q = world.query<SpotLight, GlobalTransform>();

	// Lights: fill the global buffers; the shared upload system in PrepareRenderData uploads them.
	// Runs after CalcTransform, so the light positions are those of the current frame.
	world.system<LightData>()
		.term_at(0).src<LightData>()
		.kind(Phases::CollectRenderData)
		.each([point_light_q, spot_light_q](flecs::iter& it, size_t, LightData& light_data) {
			auto world = it.world();

			auto& point_lights = global_buffer<PhongPointLight>(world, world.id<PhongPointLight>());
			auto& spot_lights  = global_buffer<PhongSpotLight>(world, world.id<PhongSpotLight>());

			point_lights.clear();
			spot_lights.clear();

			point_light_q.each([&](const PointLight& light, const GlobalTransform& transform) {
				point_lights.push_back({
					.position = glm::vec4(transform.translation, 0.f),
					.ambient = light.ambient,
					.diffuse = light.diffuse,
					.specular = light.specular,
					.linear = light.linear,
					.constant = light.constant,
					.quadratic = light.quadratic
				});
			});

			spot_light_q.each([&](const SpotLight& light, const GlobalTransform& transform) {
				spot_lights.push_back({
					.position = glm::vec4(transform.translation, 0.f),
					.direction = glm::vec4(light.direction, 0.f),
					.ambient = light.ambient,
					.diffuse = light.diffuse,
					.specular = light.specular,
					.linear = light.linear,
					.constant = light.constant,
					.quadratic = light.quadratic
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
					const auto* pipeline = world.entity(variant.pass_pipeline->pipeline).try_get<RenderPipeline>();

					if (!pipeline) {
						// the variant points to an entity without RenderPipeline: the shader does not draw in this pass
						spdlog::error("[render]: shader {} variant for pass {}: pipeline {} has no RenderPipeline",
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

	world.system<Window, RenderFrameState>()
		.kind(Phases::Clear)
		.each([](Window& window, RenderFrameState& state) {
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
			glm::mat4 light_proj = glm::ortho(-extent, extent, -extent, extent, near_plane, far_plane);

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
		});

	world.system<Camera3d, RenderView>()
		.kind(Phases::Render)
		.each([](Camera3d& camera, RenderView& view) {
			view.depth_texture = camera.depth_texture;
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

				std::ranges::sort(views, std::less<>{}, [](const ViewRef& r) {
					return std::pair{ r.view->order, r.entity.id() };
				});

				for (const auto [view_entity, view] : views) {
					if (!view_entity.has<BoundTo>(pass_entity)) {
						continue;
					}

					if (!view->target_texture && !view->depth_texture) {
						continue;
					}

					const auto* view_buffers = view_entity.try_get<ViewRenderBuffers>();

					auto color_target = SDL_GPUColorTargetInfo{
						.texture = view->target_texture,
						.clear_color = view->clear_color,
						.load_op = view->load_op,
						.store_op = SDL_GPU_STOREOP_STORE
					};
					auto depth_stencil_target = SDL_GPUDepthStencilTargetInfo{
						.texture = view->depth_texture,
						.clear_depth = 1.f,
						.load_op = SDL_GPU_LOADOP_CLEAR,
						.store_op = view->depth_store_op,
					};

					auto render_pass = SDL_BeginGPURenderPass(cmd,
						view->target_texture ? &color_target : nullptr,
						view->target_texture ? 1 : 0,
						view->depth_texture ? &depth_stencil_target : nullptr
					);

					const glm::ivec2 viewport_size = view->viewport.rect.get_size();

					SDL_PushGPUDebugGroup(cmd, std::format("camera: {}", view_entity.name().size() != 0 ? std::string(view_entity.name()) : std::to_string(view_entity.id())).c_str());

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
									auto temp = RectI::clamp(last_scissor.value(), RectI::from_xy_size(0, 0, viewport_size)).to_sdl_rect();

									SDL_SetGPUScissor(render_pass, &temp);
								}
								else {
									auto temp = SDL_Rect{
										.x = 0,
										.y = 0,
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

								const auto* pipeline = world.entity(item.pipeline_entity).try_get<RenderPipeline>();
								const auto* next_layout = pipeline ? world.entity(pipeline->layout_entity).try_get<RenderBufferLayout>() : nullptr;

								const LayoutBuffers* layout_buffers = nullptr;

								if (view_buffers && pipeline) {
									const auto found = view_buffers->layout_buffers.find(pipeline->layout_entity);

									if (found != view_buffers->layout_buffers.end()) {
										layout_buffers = &found->second;
									}
								}

								if (!pipeline || !next_layout || !layout_buffers) {
									continue;
								}

								layout = next_layout;

								SDL_BindGPUGraphicsPipeline(render_pass, pipeline->pipeline);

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

					SDL_EndGPURenderPass(render_pass);
					SDL_PopGPUDebugGroup(cmd);
				}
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
}
