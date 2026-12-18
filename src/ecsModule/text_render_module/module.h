#pragma once

#include "SDL3_ttf/SDL_ttf.h"
#include "color.h"
#include "flecs.h"
#include "glm.hpp"
#include "gpu_buffer.h"
#include "text_vertex.h"

#include <cstdint>

namespace se {
	// One group of text draw sequences: starting at seq, while the atlas stays the same.
	struct ExtractedText2d {
		flecs::entity_t entity = 0;

		glm::vec2 translation;
		glm::vec2 scale;
		float font_scale = 1.f;

		Color color;
		float outline_width = 0.f;
		Color outline_color;

		const TTF_GPUAtlasDrawSequence* seq = nullptr;
	};

	// Tag of the dynamic text geometry (RenderGeometryExtractor).
	struct Text2dGeometry {};

	// Default 2D text shader. Set up by an observer when added.
	struct TextRenderer {
		flecs::entity_t shader_entity = 0;
	};

	struct TextRenderModule {
		TextRenderModule(flecs::world& world);
		~TextRenderModule();

		TTF_TextEngine* engine;
	};

	struct RenderBufferLayout;
	struct RenderPipelineDesc;

	// Text pipeline description (text.vert + text_sdf.frag) for the given layout. Used by 2D text and
	// UI text: the shaders are the same, the layouts differ only in their uniforms.
	RenderPipelineDesc create_text_pipeline(flecs::world& world, const RenderBufferLayout& layout, flecs::entity_t layout_entity);

	// Linear clamp sampler for text atlases.
	SDL_GPUSampler* create_text_sampler(SDL_GPUDevice* gpu);

	// Appends glyph vertices and indices starting at seq, while the atlas matches seq->atlas_texture.
	// Indices are local to this call (starting at 0); the base vertex goes to the draw as vertex_offset.
	void append_text_glyphs(
		GPUBuffer<TextVertex>& vertices,
		GPUBuffer<std::uint32_t>& indices,
		const TTF_GPUAtlasDrawSequence* seq,
		glm::vec2 translation,
		glm::vec2 scale,
		float font_scale,
		const Color& color,
		float outline_width,
		const Color& outline_color
	);

	// Iterates groups of text draw sequences: func(seq) for the first sequence of every run
	// of consecutive sequences sharing an atlas.
	template<typename Func>
	void for_each_text_atlas_group(const TTF_GPUAtlasDrawSequence* seq, Func&& func) {
		SDL_GPUTexture* last_texture = nullptr;

		for (; seq; seq = seq->next) {
			if (seq->atlas_texture == last_texture) {
				continue;
			}

			last_texture = seq->atlas_texture;
			func(seq);
		}
	}
}
