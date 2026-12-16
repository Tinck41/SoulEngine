#include "module.h"

#include "ecsModule/assetModule/module.h"
#include "ecsModule/common.h"
#include "ecsModule/render_module/module.h"
#include "ecsModule/transformModule/module.h"
#include "ecsModule/cameraModule/module.h"
#include "ecsModule/windowModule/module.h"
#include "ext/matrix_transform.hpp"
#include "utils/sdl.h"

#include <ranges>

using namespace se;

SpriteModule::SpriteModule(flecs::world& world) {
	world.module<SpriteModule>();

	world.import<RenderModule>();
	world.import<TransformModule>();
	world.import<CameraModule>();

	world.component<Sprite>()
		.add(flecs::With, world.component<Transform>())
		.add(flecs::With, world.component<RenderLayers>())
		.add(flecs::With, world.component<Visible2d>())
		.add(flecs::With, world.component<Aabb>());

	world.component<Sprite>()
		.member<std::string>("path")
		.member<glm::vec2>("origin")
		.member<Color>("color")
		.member<std::optional<TextureAtlas>>("texture_atlas")
		.member<std::optional<glm::vec2>>("custom_size");

	// A sprite with a path loads its texture; a sprite without one gets the global white texture.
	// The white texture is replaced once a path is set.
	world.observer<Sprite, RenderDevice, AssetStorage>()
		.term_at(1).src<RenderDevice>()
		.term_at(2).src<AssetStorage>()
		.event(flecs::OnSet)
		.each([](flecs::entity e, Sprite& sprite, RenderDevice& device, AssetStorage& asset_storage) {
			const auto world  = e.world();
			const auto* white = world.try_get<GlobalRenderTexture>(world.id<WhiteTexture>());

			const bool has_default_texture = !sprite.texture || (white && sprite.texture == white->owner);

			if (!sprite.path.empty()) {
				if (has_default_texture) {
					sprite.texture = asset_storage.load_texture(*device.gpu, sprite.path);
				}
			}
			else if (!sprite.texture && white) {
				sprite.texture = white->owner;
			}
		});

	world.system<Sprite, RenderDevice, AssetStorage>()
		.kind(Phases::Update)
		.each([](Sprite& sprite, RenderDevice& device, AssetStorage& storage) {
			if (sprite.texture || sprite.path.empty()) {
				return;
			}
			sprite.texture = storage.load_texture(*device.gpu, sprite.path);
		});

	world.system<Sprite, Aabb, GlobalTransform>()
		.kind(Phases::Update)
		.each([](Sprite& sprite, Aabb& aabb, GlobalTransform& transform) {
			if (!sprite.texture) {
				return;
			}
			aabb.min = transform.translation;
			aabb.max = glm::vec2(transform.translation) + sprite.texture->get_size();
		});

}
