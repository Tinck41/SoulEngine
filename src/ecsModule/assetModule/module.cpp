#include "module.h"

#include "SDL3_image/SDL_image.h"
#include "ecsModule/common.h"
#include "spdlog/spdlog.h"

#include <algorithm>
#include <bit>
#include <cstring>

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

	if (const auto found = textures.find(path); found != textures.end()) {
		return found->second;
	}

	SDL_Surface* raw = IMG_Load(path.c_str());

	if (!raw) {
		spdlog::error("[assets]: failed to load texture {}: {}", path, SDL_GetError());
		return nullptr;
	}

	SDL_Surface* surface = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
	SDL_DestroySurface(raw);

	if (!surface) {
		spdlog::error("[assets]: failed to convert texture {}: {}", path, SDL_GetError());
		return nullptr;
	}

	const auto width  = static_cast<Uint32>(surface->w);
	const auto height = static_cast<Uint32>(surface->h);

	// Full mip chain, generated on the GPU from level 0: without mips minified textures alias and
	// normal maps shimmer. Mip generation blits, hence COLOR_TARGET. Samplers with max_lod 0
	// (the zero-initialized default) still read only level 0.
	const auto num_levels = static_cast<Uint32>(std::bit_width(std::max(width, height)));

	const auto texture_create_info = SDL_GPUTextureCreateInfo{
		.type = SDL_GPU_TEXTURETYPE_2D,
		.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
		.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET,
		.width = width,
		.height = height,
		.layer_count_or_depth = 1,
		.num_levels = num_levels,
	};

	SDL_GPUTexture* texture = SDL_CreateGPUTexture(&gpu, &texture_create_info);

	if (!texture) {
		spdlog::error("[assets]: failed to create texture {}: {}", path, SDL_GetError());
		SDL_DestroySurface(surface);
		return nullptr;
	}

	const auto row_bytes = static_cast<size_t>(width) * 4;

	const SDL_GPUTransferBufferCreateInfo transfer_create_info{
		.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
		.size = static_cast<Uint32>(row_bytes * height),
	};

	SDL_GPUTransferBuffer* transfer = SDL_CreateGPUTransferBuffer(&gpu, &transfer_create_info);
	auto* mapped = static_cast<std::uint8_t*>(SDL_MapGPUTransferBuffer(&gpu, transfer, false));

	// the surface pitch may be wider than its rows
	for (Uint32 y = 0; y < height; ++y) {
		std::memcpy(mapped + y * row_bytes, static_cast<const std::uint8_t*>(surface->pixels) + y * surface->pitch, row_bytes);
	}

	SDL_UnmapGPUTransferBuffer(&gpu, transfer);
	SDL_DestroySurface(surface);

	SDL_GPUCommandBuffer* cmd = SDL_AcquireGPUCommandBuffer(&gpu);
	SDL_GPUCopyPass* copy_pass = SDL_BeginGPUCopyPass(cmd);

	const SDL_GPUTextureTransferInfo source{ .transfer_buffer = transfer, .offset = 0 };
	const SDL_GPUTextureRegion destination{ .texture = texture, .mip_level = 0, .w = width, .h = height, .d = 1 };

	SDL_UploadToGPUTexture(copy_pass, &source, &destination, false);
	SDL_EndGPUCopyPass(copy_pass);

	// must be outside of any pass
	if (num_levels > 1) {
		SDL_GenerateMipmapsForGPUTexture(cmd, texture);
	}

	if (!SDL_SubmitGPUCommandBuffer(cmd)) {
		spdlog::error("[assets]: texture upload submit failed for {}: {}", path, SDL_GetError());
	}

	SDL_ReleaseGPUTransferBuffer(&gpu, transfer);

	auto result = std::make_shared<Texture>(&gpu, texture, glm::vec2(width, height));
	textures[path] = result;

	return result;
}

std::shared_ptr<Texture> AssetStorage::load_cubemap(SDL_GPUDevice& gpu, const std::string& id, const std::array<std::string, 6>& faces_path) {
	if (id.empty()) {
		return nullptr;
	}

	if (!textures.contains(id)) {
		std::array<SDL_Surface*, 6> surfaces{}; // nullptr: cleanup() may run before all faces are loaded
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

		// not inside assert: with NDEBUG the submit itself would be compiled out
		if (!SDL_SubmitGPUCommandBuffer(cmd)) {
			spdlog::error("[assets]: cubemap upload submit failed for {}: {}", id, SDL_GetError());
		}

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

