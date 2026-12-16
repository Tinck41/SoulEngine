#pragma once

#include "SDL3_ttf/SDL_ttf.h"
#include "color.h"
#include "flecs.h"
#include "glm.hpp"

#include <cstdint>

namespace se {
	// Screen projection for the UI (Camera::projection): the View source for uniform slots of UI layouts.
	struct UiViewUniform {
		glm::mat4 view_proj{ 1.f };
	};

	// UI node (background or image) -> UiVertexNew in the instance storage buffer.
	struct ExtractedNode {
		flecs::entity_t entity = 0;

		glm::vec2 translation;
		float rotation = 0.f;
		glm::vec2 size;

		glm::vec4 color;
		glm::vec4 border_color{ 0.f };
		float border_radius = 0.f;
		float border_width = 0.f;

		bool textured = false;
	};

	// One group of a text node's draw sequences: starting at seq, while the atlas stays the same.
	struct ExtractedTextNode {
		flecs::entity_t entity = 0;

		glm::vec2 translation;
		glm::vec2 scale;
		float font_scale = 1.f;

		Color color;
		float outline_width = 0.f;
		Color outline_color;

		const TTF_GPUAtlasDrawSequence* seq = nullptr;
	};

	// Node instance data in the storage buffer of ui_2.vert.hlsl (InstanceData): the layout must match.
	struct UiVertexNew {
		glm::vec3 position;
		float rotation;
		glm::vec2 scale;
		glm::vec2 padding_1;

		glm::vec2 tex_pos;
		glm::vec2 tex_size;
		glm::vec4 color{ 1.f, 1.f, 1.f, 1.f};

		glm::vec4 border_color{ 1.f, 1.f, 1.f, 1.f};
		float border_width;
		float border_radius;
		glm::vec2 padding_2;

		std::uint32_t flags;
		glm::vec3 padding_3;
	};

	enum class UiNodeShaderFlags : std::uint8_t {
		None = 0,
		Textured = 1 << 0,
	};

	// Tags: node instance data (RenderDataExtractor) and dynamic text geometry (RenderGeometryExtractor).
	struct UiNodeInstanceData {};
	struct UiTextGeometry {};

	// Default UI shaders (nodes and text). Set up by an observer when added.
	struct UiRenderer {
		flecs::entity_t node_shader = 0;
		flecs::entity_t text_shader = 0;
	};
}
