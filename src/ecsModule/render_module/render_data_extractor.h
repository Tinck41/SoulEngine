#pragma once

#include "gpu_buffer.h"   // GPUBuffer<T> derives from IGPUBuffer (upload/clear/pending_size/sdl_buffer)
#include "SDL3/SDL_gpu.h"

#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <type_traits>
#include <typeindex>
#include <utility>

namespace se {
	// Registered as a pair: world.set<RenderDataExtractor, Tag>(...)
	// Tag names the kind of data (Mesh3dInstance, Mesh3dMaterial...), not the element type,
	// so one element type (glm::mat4) can have several different extractors.
	// Layouts store tag ids (world.id<Tag>()), the extractor is fetched with
	//   world.get<RenderDataExtractor>(tag_id)
	struct RenderDataExtractor {
		// Extracted item type this extractor expects (checked in debug builds).
		std::type_index item_type = typeid(void);

		// Creates a GPUBuffer<T> of the right type for LayoutBuffers (usage comes from the slot: storage or vertex).
		std::function<std::unique_ptr<IGPUBuffer>(SDL_GPUDevice*, SDL_GPUBufferUsageFlags)> make_buffer;

		// Casts the buffer and the item to their real types and appends the data.
		std::function<void(IGPUBuffer&, const void*)> callback;

		// Projection Item -> T: exactly one element per item, casts are hidden.
		//
		//   RenderDataExtractor::make<ExtractedMesh3d>(
		//       [](const ExtractedMesh3d& m) { return m.transform; });
		template<typename Item, typename Func>
		static RenderDataExtractor make(Func func) {
			using T = std::remove_cvref_t<std::invoke_result_t<Func&, const Item&>>;

			RenderDataExtractor result;

			result.item_type = typeid(Item);

			result.make_buffer = [](SDL_GPUDevice* device, SDL_GPUBufferUsageFlags usage) -> std::unique_ptr<IGPUBuffer> {
				return std::make_unique<GPUBuffer<T>>(
					GPUBuffer<T>::create(device, SDL_GPUBufferCreateInfo{ .usage = usage }));
			};

			result.callback = [func = std::move(func)](IGPUBuffer& buffer, const void* item) mutable {
				static_cast<GPUBuffer<T>&>(buffer).push_back(func(*static_cast<const Item*>(item)));
			};

			return result;
		}

		// Manual mode: the callback decides what and how much to write (buffer type T is explicit).
		//
		//   RenderDataExtractor::make_custom<ExtractedMesh3d, glm::mat4>(
		//       [](GPUBuffer<glm::mat4>& buf, const ExtractedMesh3d& m) { buf.push_back(m.transform); });
		template<typename Item, typename T, typename Func>
		static RenderDataExtractor make_custom(Func func) {
			RenderDataExtractor result;

			result.item_type = typeid(Item);

			result.make_buffer = [](SDL_GPUDevice* device, SDL_GPUBufferUsageFlags usage) -> std::unique_ptr<IGPUBuffer> {
				return std::make_unique<GPUBuffer<T>>(
					GPUBuffer<T>::create(device, SDL_GPUBufferCreateInfo{ .usage = usage }));
			};

			result.callback = [func = std::move(func)](IGPUBuffer& buffer, const void* item) mutable {
				func(static_cast<GPUBuffer<T>&>(buffer), *static_cast<const Item*>(item));
			};

			return result;
		}

		template<typename Item>
		void extract(IGPUBuffer& buffer, const Item& item) const {
			assert(item_type == std::type_index(typeid(Item)));

			callback(buffer, &item);
		}
	};

	// Range of one item's dynamic geometry inside the layout buffers.
	struct RenderGeometryRange {
		std::uint32_t first_index   = 0;
		std::uint32_t num_indices   = 0;
		std::int32_t  vertex_offset = 0;
	};

	// Per-item dynamic geometry (text and anything else that builds vertices on the CPU every frame).
	// Registered as a pair: world.set<RenderGeometryExtractor, Tag>(...); a layout refers to it
	// with RenderBufferLayout::geometry = world.id<Tag>().
	// The callback appends one item's vertices and indices; indices are local (starting at 0 for this item),
	// the base vertex goes to the draw call as vertex_offset.
	struct RenderGeometryExtractor {
		std::type_index item_type = typeid(void);

		SDL_GPUIndexElementSize index_element_size = SDL_GPU_INDEXELEMENTSIZE_32BIT;

		std::function<std::unique_ptr<IGPUBuffer>(SDL_GPUDevice*)> make_vertices;
		std::function<std::unique_ptr<IGPUBuffer>(SDL_GPUDevice*)> make_indices;

		std::function<RenderGeometryRange(IGPUBuffer& vertices, IGPUBuffer& indices, const void* item)> callback;

		//   RenderGeometryExtractor::make<ExtractedText2d, TextVertex, uint32_t>(
		//       [](GPUBuffer<TextVertex>& vertices, GPUBuffer<uint32_t>& indices, const ExtractedText2d& text) { ... });
		template<typename Item, typename Vertex, typename Index, typename Func>
		static RenderGeometryExtractor make(Func func) {
			static_assert(sizeof(Index) == 2 || sizeof(Index) == 4, "index type must be 16 or 32 bit");

			RenderGeometryExtractor result;

			result.item_type = typeid(Item);
			result.index_element_size = sizeof(Index) == 2 ? SDL_GPU_INDEXELEMENTSIZE_16BIT : SDL_GPU_INDEXELEMENTSIZE_32BIT;

			result.make_vertices = [](SDL_GPUDevice* device) -> std::unique_ptr<IGPUBuffer> {
				return std::make_unique<GPUBuffer<Vertex>>(
					GPUBuffer<Vertex>::create(device, SDL_GPUBufferCreateInfo{ .usage = SDL_GPU_BUFFERUSAGE_VERTEX }));
			};
			result.make_indices = [](SDL_GPUDevice* device) -> std::unique_ptr<IGPUBuffer> {
				return std::make_unique<GPUBuffer<Index>>(
					GPUBuffer<Index>::create(device, SDL_GPUBufferCreateInfo{ .usage = SDL_GPU_BUFFERUSAGE_INDEX }));
			};

			result.callback = [func = std::move(func)](IGPUBuffer& vertices, IGPUBuffer& indices, const void* item) mutable {
				auto& typed_vertices = static_cast<GPUBuffer<Vertex>&>(vertices);
				auto& typed_indices  = static_cast<GPUBuffer<Index>&>(indices);

				const auto first_vertex = typed_vertices.total_size();
				const auto first_index  = typed_indices.total_size();

				func(typed_vertices, typed_indices, *static_cast<const Item*>(item));

				return RenderGeometryRange{
					.first_index   = static_cast<std::uint32_t>(first_index),
					.num_indices   = static_cast<std::uint32_t>(typed_indices.total_size() - first_index),
					.vertex_offset = static_cast<std::int32_t>(first_vertex),
				};
			};

			return result;
		}
	};
}
