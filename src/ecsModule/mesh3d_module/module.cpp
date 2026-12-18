#include "module.h"
#include "components.h"

#include "ecsModule/assetModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/light_uniform.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/render_module/render_data_extractor.h"
#include "ecsModule/windowModule/module.h"
#include "spdlog/spdlog.h"
#include "utils/sdl.h"
#include "ext/matrix_clip_space.hpp"
#include "ext/matrix_transform.hpp"
#include "gtc/quaternion.hpp"
#include "meshoptimizer.h"

using namespace se;

#define MESH3D_MAX_VERTEX_COUNT 100'000
#define MESH3D_MAX_INDEX_COUNT 100'000
#define MESH3D_MAX_INSTANCE_COUNT 100'000
#define MESH3D_MAX_POINT_LIGHT_COUNT 10 // TEMP

uint64_t group_by_relation(flecs::world_t *world, flecs::table_t *table, flecs::entity_t id, void *) {
	flecs::entity_t target = 0;

	if (ecs_search_relation(world, table, 0, id, flecs::IsA, flecs::Up, &target, nullptr, nullptr) == -1) {
		return 0;
	}

	return target;
}

namespace {
	// Per vertex tangents (xyz + handedness in w) for normal mapping. Must run before vertices are
	// welded: meshopt writes one tangent per index (corner).
	void generate_tangents(std::vector<Vertex3d>& vertices, const std::vector<uint32_t>& indices) {
		if (indices.empty()) {
			return;
		}

		std::vector<glm::vec4> tangents(indices.size());

		meshopt_generateTangents(
			&tangents[0].x, indices.data(), indices.size(),
			&vertices[0].position.x, vertices.size(), sizeof(Vertex3d),
			&vertices[0].normal.x, sizeof(Vertex3d),
			&vertices[0].uv.x, sizeof(Vertex3d)
		);

		for (size_t i = 0; i < indices.size(); ++i) {
			vertices[indices[i]].tangent = tangents[i];
		}
	}

	// Appends geometry to the global mesh buffers (uploaded by render_module) and returns its Mesh3d.
	Mesh3d append_mesh(const flecs::world& world, const std::vector<Vertex3d>& vertices, const std::vector<uint32_t>& indices) {
		Mesh3d mesh;

		mesh.vertices_offset = global_buffer<Vertex3d>(world, world.id<Vertex3d>()).append(vertices);
		mesh.indices_offset  = global_buffer<uint32_t>(world, world.id<uint32_t>()).append(indices);

		mesh.vertices_num = vertices.size();
		mesh.indices_num  = indices.size();

		return mesh;
	}

	// size.x by size.y quad in the XY plane facing +Z, counter-clockwise from the front.
	Mesh3d append_quad(const flecs::world& world, glm::vec2 size) {
		const auto half = size * 0.5f;
		const auto normal = glm::vec3(0.f, 0.f, 1.f);

		std::vector<Vertex3d> vertices = {
			Vertex3d{ .position = { -half.x,  half.y, 0.f }, .uv = { 0.f, 0.f }, .normal = normal }, // top left
			Vertex3d{ .position = { -half.x, -half.y, 0.f }, .uv = { 0.f, 1.f }, .normal = normal }, // bottom left
			Vertex3d{ .position = {  half.x, -half.y, 0.f }, .uv = { 1.f, 1.f }, .normal = normal }, // bottom right
			Vertex3d{ .position = {  half.x,  half.y, 0.f }, .uv = { 1.f, 0.f }, .normal = normal }, // top right
		};

		const std::vector<uint32_t> indices = { 0, 1, 2, 2, 3, 0 };

		generate_tangents(vertices, indices);

		return append_mesh(world, vertices, indices);
	}
}

Mesh3dModule::Mesh3dModule(flecs::world& world) {
	world.module<Mesh3dModule>();

	world.component<Mesh3dDescription::OptimizationFlags>()
		.constant("None",               Mesh3dDescription::OptimizationFlags::None)
		.constant("Indexing",           Mesh3dDescription::OptimizationFlags::Indexing)
		.constant("VertexCache",        Mesh3dDescription::OptimizationFlags::VertexCache)
		.constant("Overdraw",           Mesh3dDescription::OptimizationFlags::Overdraw)
		.constant("VertexFetch",        Mesh3dDescription::OptimizationFlags::VertexFetch)
		.constant("VertexQuantization", Mesh3dDescription::OptimizationFlags::VertexQuantization)
		.constant("IndexFiltering",     Mesh3dDescription::OptimizationFlags::IndexFiltering)
		.constant("ShadowIndexing",     Mesh3dDescription::OptimizationFlags::ShadowIndexing)
		.constant("All",                Mesh3dDescription::OptimizationFlags::All);

	world.component<Vertex3d>();
	world.component<Mesh3dInstance>();
	world.component<Mesh3dMaterail>();
	world.component<Mesh3d>()
		.member(&Mesh3d::color, "color")
		.add(flecs::OnInstantiate, flecs::Inherit)
		.add(flecs::With, world.component<Mesh3dInstance>());
	world.component<ObjAsset>()
		.member(&ObjAsset::path, "path")
		.add(flecs::OnInstantiate, flecs::Inherit);
	// not inherited: every instance gets its own copy and its own Mesh3d (the geometry is shared)
	world.component<QuadMesh3d>()
		.member(&QuadMesh3d::size, "size")
		.add(flecs::With, world.component<Transform>());
	world.component<Mesh3dQuadCache>()
		.add(flecs::Singleton);
	world.component<Mesh3dUniform>()
		.member(&Mesh3dUniform::model, "model");
	world.component<Mesh3dRenderer>()
		.add(flecs::Singleton);
	world.component<Mesh3dAllocator>()
		.add(flecs::Singleton);
	world.component<Mesh3dDescription>()
		.member(&Mesh3dDescription::texture_path, "texture_path")
		.member(&Mesh3dDescription::model_path, "model_path")
		.member(&Mesh3dDescription::model_format, "model_format")
		.member(&Mesh3dDescription::optimization_flags, "optimization_flags");

	// ---- Observers ----

	// Shader, pipelines and layouts of meshes; created once the renderer singleton is added.
	world.observer<Mesh3dRenderer, RenderDevice>()
		.term_at(1).src<RenderDevice>()
		.event(flecs::OnAdd)
		.each([](flecs::iter& it, size_t, Mesh3dRenderer& renderer, RenderDevice& device) {
			auto world = it.world();

			auto shader_entity = world.entity("mesh3d_shader");

			auto shadow_pipeline_entity = world.entity(shader_entity, "mesh3d_shadow_pipeline");
			auto shadow_layout_entiy = world.entity(shadow_pipeline_entity, "mesh3d_shadow_layout");

			auto main_pipeline_entity = world.entity(shader_entity, "mesh3d_main_pipeline");
			auto main_layout_entiy = world.entity(main_pipeline_entity, "mesh3d_main_layout");

			const auto window = world.get<WindowModule>().main_window;

			auto shadow_layout = RenderBufferLayout{
				.vert_uniforms = {
					{ .type_id = world.id<ViewUniform>(), .source = RenderUniformSlot::Source::View },
				},
				.vert_storage = {
					{ .type_id = world.id<Mesh3dInstance>() },
				},
				.vertex_buffers = {
					{ .type_id = world.id<Vertex3d>(), .source = RenderBufferSlot::Source::Global },
				},
				.index_id = world.id<uint32_t>(),
			}.items_from<ExtractedMesh3d>();

			{
				auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/shadow.vert.msl", shadow_layout);
				auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/shadow.frag.msl", shadow_layout);

				SDL_GPUVertexAttribute vertex_attr{
					.location = 0,
					.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
					.offset = offsetof(Vertex3d, position),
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
						.vertex_attributes = &vertex_attr,
						.num_vertex_attributes = 1,
					},
					.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST,
					.rasterizer_state = {
						//.fill_mode = SDL_GPU_FILLMODE_LINE,
						.cull_mode = SDL_GPU_CULLMODE_BACK,
					},
					.depth_stencil_state = {
						.compare_op = SDL_GPU_COMPAREOP_LESS,
						.enable_depth_test = true,
						.enable_depth_write = true,
					},
					.target_info = {
						.color_target_descriptions = nullptr,
						.num_color_targets = 0,
						.depth_stencil_format = SHADOW_DEPTH_FORMAT,
						.has_depth_stencil_target = true,
					},
				};

				auto pipeline = SDL_CreateGPUGraphicsPipeline(device.gpu, &pipeline_create_info);

				SDL_ReleaseGPUShader(device.gpu, vert_shader);
				SDL_ReleaseGPUShader(device.gpu, frag_shader);

				shadow_pipeline_entity.set<RenderPipeline>({
					.pipeline = pipeline,
					.layout_entity = shadow_layout_entiy,
				});
			}

			auto main_layout = RenderBufferLayout{
				.vert_uniforms = { // order = b0, b1 in mesh3d_pull.vert.hlsl
					{ .type_id = world.id<ViewUniform>(), .source = RenderUniformSlot::Source::View },
					{ .type_id = world.id<LightData>(),   .source = RenderUniformSlot::Source::Global },
				},
				.frag_uniforms = { // order = b0, b1, b2 in mesh3d_pull.frag.hlsl
					{ .type_id = world.id<ViewUniform>(),     .source = RenderUniformSlot::Source::View },
					{ .type_id = world.id<DirLightUniform>(), .source = RenderUniformSlot::Source::Global },
					{ .type_id = world.id<LightData>(),       .source = RenderUniformSlot::Source::Global },
				},
				.vert_storage = {
					{ .type_id = world.id<Mesh3dInstance>() },
				},
				.frag_storage = { // order = t4..t7 in mesh3d_pull.frag.hlsl (after the 4 sampled textures)
					{ .type_id = world.id<Mesh3dMaterail>() },
					{ .type_id = world.id<PhongPointLight>(), .source = RenderBufferSlot::Source::Global },
					{ .type_id = world.id<PhongSpotLight>(),  .source = RenderBufferSlot::Source::Global },
					{ .type_id = world.id<ShadowViewData>(), .source = RenderBufferSlot::Source::Global },
				},
				.frag_textures = { // order = t0..t3 / s0..s3 in mesh3d_pull.frag.hlsl
					{ .local_index = 0 },
					{ .local_index = 1 },
					{ .local_index = 2 },
					{ .global_id = world.id<ShadowMap>(), .source = RenderTextureSlot::Source::Global },
					{ .global_id = world.id<ShadowAtlasMap>(), .source = RenderTextureSlot::Source::Global },
				},
				.vertex_buffers = {
					{ .type_id = world.id<Vertex3d>(), .source = RenderBufferSlot::Source::Global },
				},
				.index_id = world.id<uint32_t>(),
			}.items_from<ExtractedMesh3d>();

			{
				auto vert_shader = load_vertex_shader(device.gpu, "assets/shaders/out/mesh3d_pull.vert.msl", main_layout);
				auto frag_shader = load_fragment_shader(device.gpu, "assets/shaders/out/mesh3d_pull.frag.msl", main_layout);

				// opaque geometry: no blending (on tile-based GPUs blending costs bandwidth for nothing)
				SDL_GPUColorTargetDescription color_target_description{
					.format = SDL_GetGPUSwapchainTextureFormat(device.gpu, window),
				};

				std::array<SDL_GPUVertexAttribute, 5> vertex_attrs{
					SDL_GPUVertexAttribute{
						.location = 0,
						.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
						.offset = offsetof(Vertex3d, position),
					},
					SDL_GPUVertexAttribute{
						.location = 1,
						.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4,
						.offset = offsetof(Vertex3d, color),
					},
					SDL_GPUVertexAttribute{
						.location = 2,
						.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
						.offset = offsetof(Vertex3d, uv),
					},
					SDL_GPUVertexAttribute{
						.location = 3,
						.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3,
						.offset = offsetof(Vertex3d, normal),
					},
					SDL_GPUVertexAttribute{
						.location = 4,
						.format = SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, // w: bitangent sign
						.offset = offsetof(Vertex3d, tangent),
					},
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
						//.fill_mode = SDL_GPU_FILLMODE_LINE,
						.cull_mode = SDL_GPU_CULLMODE_BACK,
					},
					.depth_stencil_state = {
						.compare_op = SDL_GPU_COMPAREOP_LESS,
						.enable_depth_test = true,
						.enable_depth_write = true,
					},
					.target_info = {
						.color_target_descriptions = &color_target_description,
						.num_color_targets = 1,
						.depth_stencil_format = SDL_GPU_TEXTUREFORMAT_D16_UNORM,
						.has_depth_stencil_target = true,
					},
				};

				// material maps: trilinear + anisotropic over the full mip chain (max_lod 0 would pin level 0)
				SDL_GPUSamplerCreateInfo material_sampler_info{
					.min_filter = SDL_GPU_FILTER_LINEAR,
					.mag_filter = SDL_GPU_FILTER_LINEAR,
					.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR,
					.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
					.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
					.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT,
					.max_anisotropy = 8.f,
					.min_lod = 0.f,
					.max_lod = 1000.f,
					.enable_anisotropy = true,
				};

				// shadow map: nearest, PCF compares texels by hand
				SDL_GPUSamplerCreateInfo shadow_sampler_info{};

				auto diffuse_map_smp  = SDL_CreateGPUSampler(device.gpu, &material_sampler_info);
				auto specular_map_smp = SDL_CreateGPUSampler(device.gpu, &material_sampler_info);
				auto normal_map_smp   = SDL_CreateGPUSampler(device.gpu, &material_sampler_info);
				auto shadow_map_smp   = SDL_CreateGPUSampler(device.gpu, &shadow_sampler_info);

				auto pipeline         = SDL_CreateGPUGraphicsPipeline(device.gpu, &pipeline_create_info);

				SDL_ReleaseGPUShader(device.gpu, vert_shader);
				SDL_ReleaseGPUShader(device.gpu, frag_shader);

				main_layout.frag_textures[0].sampler = diffuse_map_smp;
				main_layout.frag_textures[1].sampler = specular_map_smp;
				main_layout.frag_textures[2].sampler = normal_map_smp;
				main_layout.frag_textures[3].sampler = shadow_map_smp;

				// shadow atlas: nearest + clamp, PCF is done by hand inside the view tile
				SDL_GPUSamplerCreateInfo point_shadow_sampler_info{
					.min_filter = SDL_GPU_FILTER_NEAREST,
					.mag_filter = SDL_GPU_FILTER_NEAREST,
					.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST,
					.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
					.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
					.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE,
				};

				main_layout.frag_textures[4].sampler = SDL_CreateGPUSampler(device.gpu, &point_shadow_sampler_info);

				main_pipeline_entity.set<RenderPipeline>({
					.pipeline = pipeline,
					.layout_entity = main_layout_entiy,
				});
			}

			shadow_layout_entiy.set(shadow_layout);
			main_layout_entiy.set(main_layout);

			shader_entity.set<PassPipeline, ShadowPass>({
				.pipeline = shadow_pipeline_entity,
				.phase = world.id<Opaque3d>(),
			});
			shader_entity.set<PassPipeline, MainPass>({
				.pipeline = main_pipeline_entity,
				.phase = world.id<Opaque3d>(),
			});

			// shared geometry of all meshes: global registry buffers, uploaded by render_module
			create_global_buffer<Vertex3d>(world, world.id<Vertex3d>(), device.gpu, SDL_GPU_BUFFERUSAGE_VERTEX);
			create_global_buffer<uint32_t>(world, world.id<uint32_t>(), device.gpu, SDL_GPU_BUFFERUSAGE_INDEX);

			renderer.shader_entity = shader_entity;
		});

	// Loads an .obj into the global geometry buffers and makes the entity an instance of the mesh prefab.
	// Requires Mesh3dRenderer: the global geometry buffers are created together with it.
	world.observer<ObjAsset, AssetStorage, RenderDevice>()
		.term_at(1).src<AssetStorage>()
		.term_at(2).src<RenderDevice>()
		.with<Mesh3dRenderer>().src<Mesh3dRenderer>().filter()
		.event(flecs::OnSet)
		.each([](flecs::entity entity, ObjAsset& asset, AssetStorage&, RenderDevice&) {
			auto mesh_e = entity.world().entity(asset.path.c_str())
				.add(flecs::Prefab);

			// ObjAsset is inherited, so OnSet fires for every instance of a prefab: load the file once
			if (const auto* loaded = mesh_e.try_get<Mesh3d>(); loaded && loaded->indices_num > 0) {
				entity.is_a(mesh_e);
				return;
			}

			std::vector<Vertex3d> vertices;
			std::vector<uint32_t> indices;

			tinyobj::attrib_t attrib;
			std::vector<tinyobj::shape_t> shapes;
			std::vector<tinyobj::material_t> materials;

			tinyobj::LoadObj(&attrib, &shapes, &materials, nullptr, nullptr, asset.path.c_str());

			for (const auto& shape : shapes) {
				size_t index_offset = 0;

				for (const auto num_face_vertices : shape.mesh.num_face_vertices) {
					for (size_t fv = 0; fv  < num_face_vertices; ++fv) {
						const auto idx = shape.mesh.indices[fv + index_offset];

						Vertex3d vertex{}; // zero uv/normal when the .obj has none

						vertex.position.x = attrib.vertices[3 * idx.vertex_index + 0];
						vertex.position.y = attrib.vertices[3 * idx.vertex_index + 1];
						vertex.position.z = attrib.vertices[3 * idx.vertex_index + 2];

						if (idx.texcoord_index >= 0) {
							vertex.uv.x = attrib.texcoords[2 * idx.texcoord_index + 0];
							vertex.uv.y = 1.f - attrib.texcoords[2 * idx.texcoord_index + 1];
						}

						if (idx.normal_index >= 0) {
							vertex.normal.x = attrib.normals[3 * idx.normal_index + 0];
							vertex.normal.y = attrib.normals[3 * idx.normal_index + 1];
							vertex.normal.z = attrib.normals[3 * idx.normal_index + 2];
						}

						indices.push_back(vertices.size());
						vertices.push_back(vertex);
					}

					index_offset += num_face_vertices;
				}
			}

			// tangents per corner, before welding: corners with different tangents stay separate vertices
			generate_tangents(vertices, indices);

			// tinyobj yields one vertex per face corner: weld identical vertices so the post-transform
			// vertex cache works, then reorder indices for the cache and vertices for fetch locality
			if (!indices.empty()) {
				std::vector<uint32_t> remap(vertices.size());

				const auto unique_count = meshopt_generateVertexRemap(remap.data(), indices.data(), indices.size(),
					vertices.data(), vertices.size(), sizeof(Vertex3d));

				std::vector<Vertex3d> welded(unique_count);

				meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
				meshopt_remapVertexBuffer(welded.data(), vertices.data(), vertices.size(), sizeof(Vertex3d), remap.data());

				meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), welded.size());

				vertices.resize(welded.size());

				const auto fetched_count = meshopt_optimizeVertexFetch(vertices.data(), indices.data(), indices.size(),
					welded.data(), welded.size(), sizeof(Vertex3d));

				vertices.resize(fetched_count);
			}

			mesh_e.set(append_mesh(entity.world(), vertices, indices));

			entity.is_a(mesh_e);
		});

	// Loads the material maps. Matches prefabs and only owned materials: a material set on a prefab
	// is loaded once there and its instances inherit the loaded maps.
	world.observer<PhongMaterial, AssetStorage, RenderDevice>()
		.term_at(0).self()
		.term_at(1).src<AssetStorage>()
		.term_at(2).src<RenderDevice>()
		.query_flags(EcsQueryMatchPrefab)
		.event(flecs::OnSet)
		.each([](PhongMaterial& material, AssetStorage& storage, RenderDevice& device) {
			material.diffuse_map  = storage.load_texture(*device.gpu, material.diffuse_map_path);
			material.specular_map = storage.load_texture(*device.gpu, material.specular_map_path);
			material.normal_map   = storage.load_texture(*device.gpu, material.normal_map_path);
		});

	// Quad geometry is created once per size; the entity gets its own Mesh3d pointing to it.
	world.observer<const QuadMesh3d, Mesh3dQuadCache>()
		.term_at(1).src<Mesh3dQuadCache>()
		.with<Mesh3dRenderer>().src<Mesh3dRenderer>().filter()
		.event(flecs::OnSet)
		.each([](flecs::entity entity, const QuadMesh3d& quad, Mesh3dQuadCache& cache) {
			const auto found = std::ranges::find_if(cache.meshes, [&](const auto& entry) { return entry.first == quad.size; });

			if (found != cache.meshes.end()) {
				entity.set<Mesh3d>(found->second);
				return;
			}

			const auto mesh = append_quad(entity.world(), quad.size);

			cache.meshes.emplace_back(quad.size, mesh);
			entity.set<Mesh3d>(mesh);
		});

	// ---- Phases::Update ----

	world.system<Mesh3dDescription, RenderDevice, AssetStorage, Mesh3dAllocator>("mesh loader")
		.without<Mesh3d>()
		.term_at(1).src<RenderDevice>()
		.kind(Phases::Update)
		.each([] (flecs::entity entity, Mesh3dDescription& descriotion, RenderDevice& device, AssetStorage& storage, Mesh3dAllocator& allocator) {
			const auto model_string = descriotion.model_path + std::to_string(static_cast<uint8_t>(descriotion.optimization_flags));

			if (allocator.cache.contains(model_string)) {
				const auto& cached_data = allocator.cache.at(model_string);

				//entity
				//	.set(create_mesh3d_material(world))
				//	.set<Mesh3d>({
				//		.texture = storage.load_texture(*device.gpu, descriotion.texture_path),
				//		.vertex_offset = cached_data.vertex_offset,
				//		.vertex_count = cached_data.vertex_count,
				//		.index_offset = cached_data.index_offset,
				//		.index_count = cached_data.index_count,
				//	});

				return;
			}

			std::vector<Vertex3d> vertices;
			std::vector<std::uint32_t> indices;

			switch (descriotion.model_format) {
			case se::Mesh3dDescription::Format::obj: {
				tinyobj::attrib_t attrib;
				std::vector<tinyobj::shape_t> shapes;
				std::vector<tinyobj::material_t> materials;

				tinyobj::LoadObj(&attrib, &shapes, &materials, nullptr, nullptr, descriotion.model_path.c_str());

				for (const auto& shape : shapes) {
					size_t index_offset = 0;

					for (const auto num_face_vertices : shape.mesh.num_face_vertices) {
						for (size_t fv = 0; fv  < num_face_vertices; ++fv) {
							const auto idx = shape.mesh.indices[fv + index_offset];

							Vertex3d vertex{}; // zero uv/normal when the .obj has none

							vertex.position.x = attrib.vertices[3 * idx.vertex_index + 0];
							vertex.position.y = attrib.vertices[3 * idx.vertex_index + 1];
							vertex.position.z = attrib.vertices[3 * idx.vertex_index + 2];

							if (idx.texcoord_index >= 0) {
								vertex.uv.x = attrib.texcoords[2 * idx.texcoord_index + 0];
								vertex.uv.y = 1.f - attrib.texcoords[2 * idx.texcoord_index + 1];
							}

							if (idx.normal_index >= 0) {
								vertex.normal.x = attrib.normals[3 * idx.normal_index + 0];
								vertex.normal.y = attrib.normals[3 * idx.normal_index + 1];
								vertex.normal.z = attrib.normals[3 * idx.normal_index + 2];
							}

							indices.push_back(vertices.size());
							vertices.push_back(vertex);
						}

						index_offset += num_face_vertices;
					}
				}
				break;
			}
			default:
				break;
			}

			generate_tangents(vertices, indices);

			if (!static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::None)) {
				const auto optimaze_indexing            = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::Indexing);
				const auto optimaze_vetex_cache         = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::VertexCache);
				const auto optimaze_overdraw            = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::Overdraw);
				const auto optimaze_vertex_fetch        = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::VertexFetch);
				const auto optimaze_vertex_quantization = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::VertexQuantization);
				const auto optimaze_filtering           = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::IndexFiltering);
				const auto optimaze_shadow_indexing     = static_cast<bool>(descriotion.optimization_flags & Mesh3dDescription::OptimizationFlags::ShadowIndexing);


				if (optimaze_indexing) {
					std::vector<std::uint32_t> remap(vertices.size());

					const auto vertex_count = meshopt_generateVertexRemap(remap.data(), indices.data(), indices.size(), vertices.data(), vertices.size(), sizeof(Vertex3d));

					std::vector<Vertex3d> remapped_vertices(vertex_count);

					meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
					meshopt_remapVertexBuffer(remapped_vertices.data(), vertices.data(), vertices.size(), sizeof(Vertex3d), remap.data());

					vertices = std::move(remapped_vertices);
				}

				if (optimaze_vetex_cache) {
					meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), vertices.size());
				}

				if (optimaze_overdraw) {
					meshopt_optimizeOverdraw(indices.data(), indices.data(), indices.size(), &vertices[0].position.x, vertices.size(), sizeof(Vertex3d), 1.05f);
				}

				if (optimaze_vertex_fetch) {
					std::vector<Vertex3d> optimized_vertices(vertices.size());

					meshopt_optimizeVertexFetch(optimized_vertices.data(), indices.data(), indices.size(), vertices.data(), vertices.size(), sizeof(Vertex3d));

					vertices = std::move(optimized_vertices);
				}

				if (optimaze_vertex_quantization) {
					// TODO
				}

				if (optimaze_filtering) {
					indices.resize(meshopt_filterIndexBuffer(indices.data(), indices.data(), indices.size(), &vertices[0].position.x, vertices.size(), sizeof(float) * 3, sizeof(Vertex3d)));
				}

				if (optimaze_shadow_indexing) {
					std::vector<std::uint32_t> shadow_indices(indices.size());

					meshopt_generateShadowIndexBuffer(shadow_indices.data(), indices.data(), indices.size(), &vertices[0].position.x, vertices.size(), sizeof(float) * 3, sizeof(Vertex3d));
					meshopt_optimizeVertexCache(shadow_indices.data(), shadow_indices.data(), indices.size(), vertices.size());
				}
			}

			//const auto [id, pos] = request_mesh3d_allocate(allocator, std::move(vertices), std::move(indices));

			//entity
			//	.set(create_mesh3d_material(world))
			//	.set<Mesh3d>({
			//		.texture = storage.load_texture(*device.gpu, descriotion.texture_path),
			//		.vertex_offset = allocator.vertex_offset,
			//		.vertex_count = vertices.size(),
			//		.index_offset = allocator.index_offset,
			//		.index_count = indices.size(),
			//	});

			allocator.allocate_requests.push_back({
				.vertices = std::move(vertices),
				.indices = std::move(indices),
			});
		});

	// ---- Phases::CollectRenderData ----

	// Collection: one pass over meshes per frame, regardless of the number of views.
	// Fills ExtractedRenderData<ExtractedMesh3d> (what the extractors upload into buffers)
	// and the candidates (what gets drawn). Distribution to views, batching, extraction and
	// upload happen in render_module by layout.
	world.system<const Mesh3d, const GlobalTransform, const PhongMaterial*, const Shader*>()
		.group_by<Mesh3d>(group_by_relation)
		.kind(Phases::CollectRenderData)
		.run([](flecs::iter& it) {
			auto world = it.world();

			const auto& renderer = world.get<Mesh3dRenderer>();
			auto& extracted  = world.get_mut<ExtractedRenderData<ExtractedMesh3d>>().data;
			auto& candidates = world.get_mut<RenderCandidates>().items;

			extracted.clear();

			while (it.next()) {
				const auto group_id = it.group_id();

				const auto mesh_field      = it.field<const Mesh3d>(0);
				const auto transform_field = it.field<const GlobalTransform>(1);
				// a field inherited from a prefab is a single value at [0], an owned one is at [i]
				const bool mesh_self     = it.is_self(0);
				const bool material_set  = it.is_set(2);
				const bool material_self = material_set && it.is_self(2);
				const bool shader_set    = it.is_set(3);
				const bool shader_self   = shader_set && it.is_self(3);

				for (auto i : it) {
					static const PhongMaterial default_material{};

					const auto& mesh     = mesh_field[mesh_self ? i : 0];
					const auto& material = material_set ? it.field<const PhongMaterial>(2)[material_self ? i : 0] : default_material;

					if (mesh.indices_num == 0) {
						continue; // geometry is not loaded yet
					}

					flecs::entity_t shader_entity = renderer.shader_entity;

					if (shader_set) {
						const auto shader_field = it.field<const Shader>(3);
						const auto& shader = shader_field[shader_self ? i : 0];

						if (shader.entity) {
							shader_entity = shader.entity;
						}
					}

					SDL_GPUTexture* diffuse  = material.diffuse_map  ? &material.diffuse_map->get_gpu_texture()  : nullptr;
					SDL_GPUTexture* specular = material.specular_map ? &material.specular_map->get_gpu_texture() : nullptr;
					SDL_GPUTexture* normal   = material.normal_map   ? &material.normal_map->get_gpu_texture()   : nullptr;

					const auto entity_id = it.entity(i).id();

					candidates.push_back(RenderItem{
						.entity          = entity_id,
						.shader_entity   = shader_entity,
						.extracted_index = extracted.size(),
						.sort_value      = static_cast<float>(group_id),
						.textures        = { diffuse, specular, normal },   // order = local_index of the layout's texture slots
						.num_indices     = static_cast<uint32_t>(mesh.indices_num),
						.first_index     = static_cast<uint32_t>(mesh.indices_offset),
						.vertex_offset   = static_cast<int32_t>(mesh.vertices_offset),
					});

					extracted.push_back(ExtractedMesh3d{
						.entity          = entity_id,
						.group_id        = group_id,
						.vertices_offset = mesh.vertices_offset,
						.indices_offset  = mesh.indices_offset,
						.vertices_size   = mesh.vertices_num,
						.indices_size    = mesh.indices_num,
						.diffuse_map     = diffuse,
						.specular_map    = specular,
						.normal_map      = normal,
						.transform       = transform_field[i].matrix,
						.normal_matrix   = glm::mat4(glm::transpose(glm::inverse(glm::mat3(transform_field[i].matrix)))),
						.color           = mesh.color,
						.shininess       = material.shininess,
					});
				}
			}
		});

	// ---- Singletons ----

	world.add<Mesh3dAllocator>();
	world.add<Mesh3dQuadCache>();
	world.add<ExtractedRenderData<ExtractedMesh3d>>();

	world.set<RenderDataExtractor, Mesh3dMaterail>(RenderDataExtractor::make<ExtractedMesh3d>(
		[](const ExtractedMesh3d& m) {
			return Mesh3dMaterail{ .shininess = m.shininess };
		}
	));
	world.set<RenderDataExtractor, Mesh3dInstance>(RenderDataExtractor::make<ExtractedMesh3d>(
		[](const ExtractedMesh3d& m) {
			return Mesh3dInstance{
				.model = m.transform,
				.normal_matrix = m.normal_matrix,
				.flags = static_cast<uint32_t>(m.diffuse_map ? Mesh3dShaderFlags::Textured : Mesh3dShaderFlags::None)
					| static_cast<uint32_t>(m.normal_map ? Mesh3dShaderFlags::HasNormalMap : Mesh3dShaderFlags::None),
			};
		}
	));

	world.add<Mesh3dRenderer>();
}
