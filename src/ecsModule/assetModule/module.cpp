#include "module.h"

#include "SDL3_image/SDL_image.h"
#include "ecsModule/common.h"
#include "spdlog/spdlog.h"

using namespace se;

#define FONT_BASE_SIZE 64

void AssetStorage::update() {
	auto it = textures.begin();

	while (it != textures.end()) {
		if (it->second.use_count() == 0) {
			it = textures.erase(it);
		} else {
			++it;
		}
	}
}

std::shared_ptr<Texture> AssetStorage::load_texture(SDL_GPUDevice& gpu, const std::string& path) {
	if (path.empty()) {
		return nullptr;
	}

	if (!textures.contains(path)) {
		auto copy_cmd_buf = SDL_AcquireGPUCommandBuffer(&gpu);
		auto copy_pass = SDL_BeginGPUCopyPass(copy_cmd_buf);

		glm::ivec2 size;

		auto texture = IMG_LoadGPUTexture(&gpu, copy_pass, path.c_str(), &size.x, &size.y);

		SDL_EndGPUCopyPass(copy_pass);
		assert(SDL_SubmitGPUCommandBuffer(copy_cmd_buf) && SDL_GetError());

		textures[path] = std::make_shared<Texture>(&gpu, texture, size);
	}

	return textures.at(path);
}

std::shared_ptr<Texture> AssetStorage::load_cubemap(SDL_GPUDevice& gpu, const std::string& id, const std::array<std::string, 6>& faces_path) {
	if (id.empty()) {
		return nullptr;
	}

	if (!textures.contains(id)) {
		std::array<SDL_Surface*, 6> surfaces;
		glm::ivec2 size;

		const auto cleanup = [&surfaces] {
			for (const auto surface : surfaces) {
				if (!surface) {
					continue;
				}

				SDL_DestroySurface(surface);
			}
		};

		for (size_t i = 0; i < faces_path.size(); ++i) {
			const auto raw = IMG_Load(faces_path[i].c_str());

			if (!raw) {
				cleanup();

				return nullptr;
			}

			const auto converted = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);

			SDL_DestroySurface(raw);

			if (!converted) {
				cleanup();

				return nullptr;
			}

			if (i == 0) {
				size.x = converted->w;
				size.y = converted->h;
			}
			else if (converted->w != size.x || converted->h != size.y) {
				cleanup();

				return nullptr;
			}

			surfaces[i] = converted;
		}

		auto texture_create_info = SDL_GPUTextureCreateInfo{
			.type = SDL_GPU_TEXTURETYPE_CUBE,
			.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
			.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
			.width = static_cast<Uint32>(size.x),
			.height = static_cast<Uint32>(size.y),
			.layer_count_or_depth = 6,
			.num_levels = 1,
		};

		const auto texture = SDL_CreateGPUTexture(&gpu, &texture_create_info);

		const auto face_bytes = size.x * size.y * 4;
		const auto buffer_size = face_bytes * 6;

		SDL_GPUTransferBufferCreateInfo transfer_buffer_create_info{
			.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
			.size = static_cast<Uint32>(buffer_size),
		};

		const auto tex_transfer_buf = SDL_CreateGPUTransferBuffer(&gpu, &transfer_buffer_create_info);
		const auto tex_transfer_mem = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(&gpu, tex_transfer_buf, false));

		const auto row_bytes = static_cast<size_t>(size.x * 4);

		for (uint32_t i = 0; i < 6; ++i) {
			const auto dst = tex_transfer_mem + i * face_bytes;
			const auto pixels = static_cast<uint8_t*>(surfaces[i]->pixels);
			const auto pitch = surfaces[i]->pitch;

			for (int y = 0; y < size.y; ++y) {
				std::memcpy(dst + y * row_bytes, pixels + y * pitch, row_bytes);
			}
		}

		cleanup();

		SDL_UnmapGPUTransferBuffer(&gpu, tex_transfer_buf);

		auto cmd = SDL_AcquireGPUCommandBuffer(&gpu);
		auto copy_pass = SDL_BeginGPUCopyPass(cmd);

		for (size_t i = 0; i < 6; ++i) {
			SDL_GPUTextureTransferInfo texture_transfer_info{
				.transfer_buffer = tex_transfer_buf,
				.offset = static_cast<Uint32>(i * face_bytes),
			};
			SDL_GPUTextureRegion texture_region{
				.texture = texture,
				.layer = static_cast<Uint32>(i),
				.w = static_cast<Uint32>(size.x),
				.h = static_cast<Uint32>(size.y),
				.d = 1,
			};

			SDL_UploadToGPUTexture(copy_pass, &texture_transfer_info, &texture_region, false);
		}

		SDL_EndGPUCopyPass(copy_pass);
		assert(SDL_SubmitGPUCommandBuffer(cmd) && SDL_GetError());
		SDL_ReleaseGPUTransferBuffer(&gpu, tex_transfer_buf);

		textures[id] = std::make_shared<Texture>(&gpu, texture, size);
	}

	return textures.at(id);
}

std::shared_ptr<Font> AssetStorage::load_font(const std::string& path) {
	return load_font(path, FONT_BASE_SIZE);
}

std::shared_ptr<Font> AssetStorage::load_font(const std::string& path, float size) {
	if (!fonts.contains(path)) {
		TTF_Font* resource = TTF_OpenFont(path.c_str(), size);

		if (!resource) {
			spdlog::error(SDL_GetError());

			return nullptr;
		}

		if (!TTF_SetFontSDF(resource, true)) { // TODO: world->get<AppConfig>().use_sdf;
			spdlog::info(SDL_GetError());
		}

		fonts[path] = std::make_shared<Font>(resource, path);
	}

	return fonts.at(path);
}

AssetModule::AssetModule(flecs::world& world) {
	world.module<AssetModule>();

	world.component<AssetStorage>().add(flecs::Singleton) ;

	world.system<AssetStorage>()
		.kind(Phases::Update)
		.each([](AssetStorage& storage) {
			storage.update();
		});

	world.add<AssetStorage>();
}

