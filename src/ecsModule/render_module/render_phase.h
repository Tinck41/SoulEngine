#pragma once

#include "ecsModule/cameraModule/module.h"
#include "ecsModule/transformModule/module.h"
#include "default_uniform.h"
#include "glm.hpp"
#include "flecs.h"
#include "SDL3/SDL.h"
#include "rect.h"
#include "gpu_buffer.h"

#include <array>
#include <cassert>
#include <compare>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <vector>

namespace se {
	class Texture;
	class Aabb;

	// Fixed-capacity texture list of a draw item: lives inline, so creating and copying
	// items never allocates. Order = local_index of the layout's Item texture slots.
	struct RenderTextures {
		static constexpr std::size_t capacity = 4;

		std::array<SDL_GPUTexture*, capacity> data{};
		std::uint8_t count = 0;

		RenderTextures() = default;

		RenderTextures(std::initializer_list<SDL_GPUTexture*> textures) {
			assert(textures.size() <= capacity && "too many textures for a render item");

			for (auto* texture : textures) {
				if (count == capacity) {
					break; // release builds: drop the extra textures instead of writing out of bounds
				}

				data[count++] = texture;
			}
		}

		std::size_t size() const { return count; }

		SDL_GPUTexture* operator[](std::size_t index) const {
			assert(index < count);
			return data[index];
		}

		// unused tail entries are always nullptr, so comparing whole arrays is exact
		bool operator==(const RenderTextures&) const = default;
		auto operator<=>(const RenderTextures&) const = default;
	};

	// Draw item.
	// A module pushes a candidate into RenderCandidates (with shader_entity); the render_module queue picks
	// the pipeline, layout and phase by pass kind and copies the item into (RenderItems, phase) of each view.
	// One item = one instance: the batcher merges adjacent items with the same key,
	// the batch head draws batch_size instances.
	struct RenderItem {
		flecs::entity_t entity          = 0;
		flecs::entity_t pipeline_entity = 0; // set by the queue
		flecs::entity_t layout_entity   = 0; // set by the queue (the pipeline's layout)
		flecs::entity_t shader_entity   = 0; // candidate: what to draw it with

		size_t extracted_index = 0; // index into the module's ExtractedRenderData<Item>

		float sort_value = 0.f;

		std::optional<RectI> scissor;

		RenderTextures textures;

		// indices per instance (or vertices for non-indexed draws)
		std::uint32_t num_indices    = 0;
		std::uint32_t num_instances  = 0;
		std::uint32_t first_index    = 0;
		std::int32_t  vertex_offset  = 0;
		std::uint32_t first_instance = 0;

		std::uint32_t batch_size = 0;

		// false: the item is never merged with its neighbours. Needed when the geometry range is assigned
		// only during extraction (layout with a RenderGeometryExtractor, e.g. text): at batching time
		// first_index/num_indices of such items are still zero and equal.
		bool batchable = true;
	};

	using RenderItems = std::vector<RenderItem>;

	// Phase sort policy: component on the phase entity (Opaque3d, Transparent2d, ...).
	struct PhaseSort {
		enum class Mode : uint8_t {
			Batch,       // by batch key: maximum merging, draw order does not matter
			BackToFront, // sort_value descending
			Ascending,   // sort_value ascending, stable: 2D/UI layering order
		};

		Mode mode = Mode::Batch;
	};

	struct RenderPhases {
		std::vector<flecs::entity> order;
	};
}
