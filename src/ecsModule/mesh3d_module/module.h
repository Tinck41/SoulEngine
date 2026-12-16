#pragma once

#include "ecsModule/mesh3d_module/components.h"
#include "ecsModule/render_module/light_uniform.h"
#include "ecsModule/render_module/render_phase.h"
#include "ecsModule/render_module/material.h"
#include "ecsModule/render_module/module.h"

#include "flecs.h"
#include "glm.hpp"

namespace se {
	struct ExtractedMesh3d {
		flecs::entity_t entity;
		flecs::entity_t pipeline_entity;

		uint64_t group_id;

		size_t vertices_offset = 0;
		size_t indices_offset = 0;

		size_t vertices_size = 0;
		size_t indices_size = 0;

		SDL_GPUTexture* diffuse_map = nullptr;
		SDL_GPUTexture* specular_map = nullptr;

		glm::mat4 transform;
		Color color;

		PhongMaterial material;
	};

	struct Mesh3dInstance {
		glm::mat4 model;
		uint32_t flags = 0;
		uint32_t padding[3];
	};

	struct Mesh3dMaterail : public PhongMaterial {};

	// Default mesh shader (shadow and main pass variants). Set up by an observer when added.
	// Vertices and indices of all meshes live in the global registry buffers:
	//   global_buffer<Vertex3d>(world, world.id<Vertex3d>()), global_buffer<uint32_t>(world, world.id<uint32_t>())
	struct Mesh3dRenderer {
		flecs::entity_t shader_entity = 0;
	};


	struct Mesh3dModule {
		Mesh3dModule(flecs::world& world);
	};

	enum class Mesh3dShaderFlags : uint32_t {
		None = 0,
		Textured = 1 << 0,
	};

	//std::pair<uint64_t, uint64_t> request_mesh3d_allocate(Mesh3dAllocator& allocator, std::vector<Vertex3d> vertices, std::vector<uint32_t> indices);
}
