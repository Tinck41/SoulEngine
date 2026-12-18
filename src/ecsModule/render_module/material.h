#pragma once

#include "SDL3/SDL.h"
#include "ecsModule/render_module/module.h"
#include "flecs.h"
#include "gpu_buffer.h"
#include "render_target_format.h"
#include "utils/sdl.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace se {
	// Everything about a graphics pipeline except its targets: the formats come from the view being
	// drawn (RenderView::format), and RenderPipelineCache creates the SDL pipeline per target format.
	// Owns its shaders (released with the description, not after the first pipeline) and the arrays
	// the SDL create info points into. Move-only: a copy would release the shaders twice.
	struct RenderPipelineDesc {
		SDL_GPUDevice* device = nullptr;

		SDL_GPUShader* vertex_shader   = nullptr;
		SDL_GPUShader* fragment_shader = nullptr;

		std::vector<SDL_GPUVertexBufferDescription> vertex_buffers;
		std::vector<SDL_GPUVertexAttribute> vertex_attributes;

		SDL_GPUPrimitiveType primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
		SDL_GPURasterizerState rasterizer_state{};
		SDL_GPUDepthStencilState depth_stencil_state{}; // applied only when the view has a depth target
		SDL_GPUColorTargetBlendState blend_state{};     // of the color target, when the view has one

		// RenderBufferLayout: the resource contract of this pipeline's shaders
		flecs::entity_t layout_entity = 0;

		RenderPipelineDesc() = default;
		~RenderPipelineDesc() { release(); }

		RenderPipelineDesc(RenderPipelineDesc&& other) noexcept { *this = std::move(other); }
		RenderPipelineDesc& operator=(RenderPipelineDesc&& other) noexcept {
			if (this != &other) {
				release();

				device              = std::exchange(other.device, nullptr);
				vertex_shader       = std::exchange(other.vertex_shader, nullptr);
				fragment_shader     = std::exchange(other.fragment_shader, nullptr);
				vertex_buffers      = std::move(other.vertex_buffers);
				vertex_attributes   = std::move(other.vertex_attributes);
				primitive_type      = other.primitive_type;
				rasterizer_state    = other.rasterizer_state;
				depth_stencil_state = other.depth_stencil_state;
				blend_state         = other.blend_state;
				layout_entity       = other.layout_entity;
			}

			return *this;
		}

		RenderPipelineDesc(const RenderPipelineDesc&) = delete;
		RenderPipelineDesc& operator=(const RenderPipelineDesc&) = delete;

	private:
		void release() {
			if (device && vertex_shader)   SDL_ReleaseGPUShader(device, vertex_shader);
			if (device && fragment_shader) SDL_ReleaseGPUShader(device, fragment_shader);

			vertex_shader   = nullptr;
			fragment_shader = nullptr;
		}
	};

	// Builds a description from a pipeline create info the usual way: takes ownership of its shaders,
	// copies its vertex input arrays, rasterizer, depth stencil and blend state (of color target 0).
	// target_info is ignored: formats come from the view.
	RenderPipelineDesc make_pipeline_desc(SDL_GPUDevice* device, const SDL_GPUGraphicsPipelineCreateInfo& info, flecs::entity_t layout_entity);

	// SDL pipelines by (description entity, target format), created on first use by the render loop.
	// A failed creation is cached as nullptr too, so it is reported once and not retried every frame.
	struct RenderPipelineCache {
		struct Key {
			flecs::entity_t desc = 0;
			RenderTargetFormat target;

			bool operator==(const Key&) const = default;
		};

		struct KeyHash {
			std::size_t operator()(const Key& key) const {
				return std::hash<flecs::entity_t>{}(key.desc) ^ (RenderTargetFormatHash{}(key.target) * 31);
			}
		};

		SDL_GPUDevice* device = nullptr;
		std::unordered_map<Key, SDL_GPUGraphicsPipeline*, KeyHash> pipelines;

		SDL_GPUGraphicsPipeline* get(flecs::entity_t desc_entity, const RenderPipelineDesc& desc, const RenderTargetFormat& target);

		// Drops (and releases) every pipeline built from this description: it changed or went away.
		void invalidate(flecs::entity_t desc_entity);

		RenderPipelineCache() = default;
		~RenderPipelineCache();

		RenderPipelineCache(RenderPipelineCache&& other) noexcept
			: device(std::exchange(other.device, nullptr)), pipelines(std::move(other.pipelines)) {}
		RenderPipelineCache& operator=(RenderPipelineCache&& other) noexcept {
			std::swap(device, other.device);
			std::swap(pipelines, other.pipelines);
			return *this;
		}

		RenderPipelineCache(const RenderPipelineCache&) = delete;
		RenderPipelineCache& operator=(const RenderPipelineCache&) = delete;
	};

	struct RenderBufferSlot {
		enum class Source : uint8_t {
			Local,
			Global,
		};

		flecs::id type_id;
		Source source = Source::Local;
	};

	struct RenderUniformSlot {
		enum class Source : uint8_t {
			View,
			Global,
		};

		flecs::id type_id;
		Source source = Source::Global;
	};

	struct RenderTextureSlot {
		enum class Source : uint8_t {
			Item,
			Global,
		};

		uint32_t local_index  = 0;
		flecs::id_t global_id = 0;

		Source source = Source::Item;

		SDL_GPUSampler* sampler = nullptr;
		SDL_GPUTexture* fallback = nullptr;
	};

	// Defined in module.h; module.h and material.h include each other, so a forward declaration
	// is needed here: the type must be complete only when items_from<Item> is instantiated.
	template<typename T>
	struct ExtractedRenderData;

	// Raw view of ExtractedRenderData<Item>::data: resolved once per frame,
	// after that accessing an element is pointer arithmetic.
	struct ItemSpan {
		const std::byte* data = nullptr;
		size_t stride = 0;
		size_t count  = 0;

		const void* at(size_t index) const {
			assert(index < count);
			return data + index * stride;
		}
	};

	struct RenderBufferLayout {
		std::vector<RenderUniformSlot> vert_uniforms;
		std::vector<RenderUniformSlot> frag_uniforms;

		std::vector<RenderBufferSlot> vert_storage;
		std::vector<RenderBufferSlot> frag_storage;

		std::vector<RenderTextureSlot> vert_textures;
		std::vector<RenderTextureSlot> frag_textures;

		// Vertex buffers by binding slot (0, 1, ...).
		// Global: a buffer from the GlobalRenderBuffer registry (static geometry).
		// Local: per-instance data from a RenderDataExtractor (buffer with VERTEX usage), for
		//        pipelines with input_rate INSTANCE: one element per item.
		// With geometry != 0 slot 0 holds the dynamic geometry and these buffers start at slot 1.
		std::vector<RenderBufferSlot> vertex_buffers;

		// Global index buffer (0: non-indexed, unless geometry is set).
		flecs::id_t index_id = 0;
		SDL_GPUIndexElementSize index_element_size = SDL_GPU_INDEXELEMENTSIZE_32BIT;

		// RenderGeometryExtractor (tag id): dynamic per-item vertices and indices
		// (e.g. text). The item's draw range is assigned during extraction.
		flecs::id_t geometry = 0;

		// Vertex pulling: the shader derives the instance as SV_VertexID / num_indices (not SV_InstanceID).
		// A batch is then drawn with one non-indexed draw of num_indices * batch_size vertices.
		bool instances_from_vertex_id = false;

		// Extracted item type: extractors of Local slots must expect the same type.
		std::type_index item_type = typeid(void);

		// Returns a view of the extracted items array. Call once per frame:
		// vector::data() changes when it grows during collection, so never keep the pointer across frames.
		ItemSpan (*items)(flecs::world&) = nullptr;

		template<typename Item>
		RenderBufferLayout& items_from() {
			item_type = typeid(Item);
			items = [](flecs::world& world) -> ItemSpan {
				const auto& data = world.get<ExtractedRenderData<Item>>().data;

				return {
					.data   = reinterpret_cast<const std::byte*>(data.data()),
					.stride = sizeof(Item),
					.count  = data.size(),
				};
			};
			return *this;
		}
	};

	// Shader stages whose resource counts come from the layout, so the shader declaration
	// and the bindings made by the render loop can never disagree.
	inline SDL_GPUShader* load_vertex_shader(SDL_GPUDevice* gpu, std::string_view path, const RenderBufferLayout& layout) {
		return load_shader(*gpu, path,
			static_cast<std::uint32_t>(layout.vert_uniforms.size()),
			static_cast<std::uint32_t>(layout.vert_textures.size()),
			static_cast<std::uint32_t>(layout.vert_storage.size()));
	}

	inline SDL_GPUShader* load_fragment_shader(SDL_GPUDevice* gpu, std::string_view path, const RenderBufferLayout& layout) {
		return load_shader(*gpu, path,
			static_cast<std::uint32_t>(layout.frag_uniforms.size()),
			static_cast<std::uint32_t>(layout.frag_textures.size()),
			static_cast<std::uint32_t>(layout.frag_storage.size()));
	}

	struct PassPipeline {
		flecs::entity_t pipeline;
		flecs::entity_t phase;
	};

	// Shader override for an entity or a prefab (inherited). Without it the module
	// uses its default shader (for meshes: Mesh3dRenderer::shader_entity).
	struct Shader {
		flecs::entity_t entity = 0;
	};

	// Buffers of one layout for one view.
	// Copy is deleted explicitly: std::vector and std::unordered_map do not constrain their
	// copy constructor, so std::is_copy_constructible is true for them even with unique_ptr
	// inside, and Flecs tries to generate a copy hook that does not compile.
	struct LayoutBuffers {
		// Local slots, in layout slot order
		std::vector<std::unique_ptr<IGPUBuffer>> vert_storage;
		std::vector<std::unique_ptr<IGPUBuffer>> frag_storage;
		std::vector<std::unique_ptr<IGPUBuffer>> vertex_buffers;

		// dynamic geometry (layout.geometry)
		std::unique_ptr<IGPUBuffer> geometry_vertices;
		std::unique_ptr<IGPUBuffer> geometry_indices;

		template<typename Func>
		void for_each(Func&& func) {
			for (auto& b : vert_storage)   func(*b);
			for (auto& b : frag_storage)   func(*b);
			for (auto& b : vertex_buffers) func(*b);
			if (geometry_vertices) func(*geometry_vertices);
			if (geometry_indices)  func(*geometry_indices);
		}

		LayoutBuffers() = default;
		LayoutBuffers(LayoutBuffers&&) noexcept = default;
		LayoutBuffers& operator=(LayoutBuffers&&) noexcept = default;
		LayoutBuffers(const LayoutBuffers&) = delete;
		LayoutBuffers& operator=(const LayoutBuffers&) = delete;
	};

	struct ViewRenderBuffers {
		std::unordered_map<flecs::entity_t, LayoutBuffers> layout_buffers;

		ViewRenderBuffers() = default;
		ViewRenderBuffers(ViewRenderBuffers&&) noexcept = default;
		ViewRenderBuffers& operator=(ViewRenderBuffers&&) noexcept = default;
		ViewRenderBuffers(const ViewRenderBuffers&) = delete;
		ViewRenderBuffers& operator=(const ViewRenderBuffers&) = delete;
	};

}
