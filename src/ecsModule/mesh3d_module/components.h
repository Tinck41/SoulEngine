#pragma once

#include "texture.h"
#include "tiny_obj_loader.h"
#include "arena.h"
#include "gpu_buffer.h"
#include "flecs.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace se {
	struct Vertex3d {
		glm::vec3 position;
		glm::vec4 color{ 1.f, 1.f, 1.f, 1.f};
		glm::vec2 uv;
		glm::vec3 normal;
		glm::vec4 tangent;
	};

	// Geometry of a mesh in the global Vertex3d / uint32_t buffers. Surface maps live in PhongMaterial.
	struct Mesh3d {
		Color color;

		size_t vertices_offset = 0;
		size_t indices_offset = 0;

		size_t vertices_num = 0;
		size_t indices_num = 0;
	};

	struct Mesh3dUniform {
		glm::mat4 model;
	};

	struct Mesh3dDescription {
		enum class OptimizationFlags : uint8_t {
			None               = 0,
			Indexing           = 1 << 0,
			VertexCache        = 1 << 1,
			Overdraw           = 1 << 2,
			VertexFetch        = 1 << 3,
			VertexQuantization = 1 << 4,
			IndexFiltering     = 1 << 5,
			ShadowIndexing     = 1 << 6,

			All = Indexing | VertexCache | Overdraw | VertexFetch | VertexQuantization | IndexFiltering | ShadowIndexing,
		};

		friend constexpr OptimizationFlags operator|(OptimizationFlags lhs, OptimizationFlags rhs) {
			using base_t = std::underlying_type_t<OptimizationFlags>;

			return static_cast<OptimizationFlags>(
				static_cast<base_t>(lhs) | static_cast<base_t>(rhs)
			);
		}
		friend constexpr OptimizationFlags operator&(OptimizationFlags lhs, OptimizationFlags rhs) {
			using base_t = std::underlying_type_t<OptimizationFlags>;

			return static_cast<OptimizationFlags>(
				static_cast<base_t>(lhs) & static_cast<base_t>(rhs)
			);
		}

		enum class Format : std::uint8_t {
			obj,
			fbx,
			gltf,
		};

		std::string texture_path;
		std::string model_path;

		Format model_format;

		OptimizationFlags optimization_flags = OptimizationFlags::All;
	};

	// .obj model: loaded once per path into a mesh prefab that the entity inherits Mesh3d from.
	struct ObjAsset {
		std::string path;
	};

	// Procedural quad mesh: a size.x by size.y rectangle in the XY plane facing +Z, centered on the
	// origin (rotate the entity, e.g. -90 degrees around X, for a floor). uv (0, 0) is the top-left corner.
	// Geometry is shared by all quads of the same size; the entity gets its own Mesh3d pointing to it.
	struct QuadMesh3d {
		glm::vec2 size{ 1.f, 1.f };
	};

	// Quad geometry already in the global buffers, by size.
	struct Mesh3dQuadCache {
		std::vector<std::pair<glm::vec2, Mesh3d>> meshes;
	};

	struct Mesh3dCachedData {
		uint64_t vertex_offset = 0;
		uint64_t vertex_count = 0;
		uint64_t index_offset  = 0;
		uint64_t index_count  = 0;
	};

	struct Mesh3dAllocator {
		struct AllocateRequest {
			std::vector<Vertex3d> vertices;
			std::vector<uint32_t> indices;
		};

		std::vector<AllocateRequest> allocate_requests;

		uint64_t vertex_offset = 0;
		uint64_t index_offset  = 0;

		std::unordered_map<std::string, Mesh3dCachedData> cache; 
	};

}
