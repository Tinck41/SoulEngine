#include "module.h"

#include "ecsModule/common.h"
#include "SDL3_ttf/SDL_ttf.h"
#include "ecsModule/spriteModule/module.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/meshModule/module.h"
#include "ecsModule/cameraModule/module.h"
#include "ecsModule/windowModule/module.h"
#include "ext/matrix_transform.hpp"
#include "utils/sdl.h"
#include "font.h"

using namespace se;

TextModule::TextModule(flecs::world& world) {
	world.module<TextModule>();

	//world.import<RenderModule>();
	world.import<CameraModule>();
	//world.import<SpriteRenderModule>();
	world.import<TransformModule>();

	world.component<TextFont>()
		.member(&TextFont::size, "size")
		.member(&TextFont::alignment, "alignment");
	world.component<TextData>()
		.member<glm::ivec2>("size");

	world.component<TextColor>()
		.is_a<Color>();

	world.component<TextOutline>()
		.member(&TextOutline::width, "width")
		.member(&TextOutline::color, "color");

	world.component<TextShadow>()
		.member(&TextShadow::shift, "shift")
		.member(&TextShadow::color, "color");

	world.component<InitText>();

	world.component<TextComputed>()
		.member(&TextComputed::computed_text, "computed_text");

	world.component<Text2d>()
		.is_a<std::string>()
		.add(flecs::With, world.component<InitText>())
		.add(flecs::With, world.component<TextComputed>())
		.add(flecs::With, world.component<RenderLayers>())
		.add(flecs::With, world.component<Aabb>())
		.add(flecs::With, world.component<Visible2d>())
		.add(flecs::With, world.component<TextData>())
		.add(flecs::With, world.component<TextFont>())
		.add(flecs::With, world.component<TextColor>())
		.add(flecs::With, world.component<Transform>());

	world.observer<TextFont>()
		.event(flecs::OnSet)
		.each([](flecs::entity entity, TextFont& font) {
			if (font.handle) {
				font.font_scale = font.size / font.handle->get_size();

				TTF_GetFontDPI(font.handle->get_resource(), &font.font_dpi.x, &font.font_dpi.y);

				entity.add<InitText>();
			}
		});

	world.observer<TextComputed>()
		.event(flecs::OnSet)
		.each([](flecs::entity entity, TextComputed&) {
			entity.add<InitText>();
		});

	world.system<TextData, GlobalTransform, Aabb>()
		.with<Text2d>()
		.kind(Phases::Update)
		.each([](TextData& data, GlobalTransform& transform, Aabb& aabb) {
			aabb.min = transform.translation;
			aabb.max = glm::vec2(transform.translation) + glm::vec2(data.size);
		});

	TTF_Init();

}
