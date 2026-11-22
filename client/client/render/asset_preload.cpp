//
//  asset_preload.cpp
//  client
//
//  Created by Antony Searle on 2026-11-08.
//

#include "asset_preload.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <unistd.h>   // mkdtemp (test)
#include <system_error>

#include "load_timing.hpp"
#include "test.hpp"

namespace wry {

    namespace {

        // Owns the slot's publication: whatever `value` holds when this
        // dies is published, nullopt included.  It is the task's
        // parameter, so it lives in the coroutine frame from the call:
        // a task that completes publishes its value as the frame is
        // destroyed after co_return, and one destroyed without ever
        // running (its scope stopped first) publishes nothing, so a
        // waiting take always wakes
        template<typename T>
        struct Publisher {
            std::shared_ptr<AssetPreload::Slot<T>> slot;
            std::optional<T> value;
            explicit Publisher(std::shared_ptr<AssetPreload::Slot<T>> s) : slot(std::move(s)) {}
            Publisher(Publisher&&) = default;
            ~Publisher() {
                if (slot)
                    slot->publish(std::move(value));
            }
        };

        // A file that is missing or that libpng refuses publishes
        // nothing: the caller's own load deals with it
        coroutine::Task decode_image(Publisher<AssetPreload::StampedImage> out, std::string path, bool premultiplied) {
            LoadTimer timer("preload image ", path.c_str());
            AssetPreload::StampedImage result;
            result.stamp = AssetPreload::stamp_of(path);
            std::optional<matrix<RGBA8Unorm_sRGB>> image = try_from_png(path.c_str());
            if (image) {
                if (premultiplied)
                    multiply_alpha_inplace(*image);
                result.image = std::move(*image);
                out.value = std::move(result);
            }
            co_return;
        }

        // A file that cannot be read publishes nothing: the synchronous
        // load reports why
        coroutine::Task decode_model(Publisher<AssetPreload::StampedModel> out, std::string path) {
            LoadTimer timer("preload model ", path.c_str());
            AssetPreload::StampedModel result;
            AssetPreload::stamps_of(path, result.stamps);
            std::optional<gltf::Model> model = gltf::load(path);
            if (model) {
                result.model = std::move(*model);
                out.value = std::move(result);
            }
            co_return;
        }

        // On a cache hit the two parts are independent: the decode as a
        // child, the field (the longer, ~380 ms Debug) here, so that the
        // field starts when this task does (a child joins the back of the
        // pool's queue); the join's acquire of the child's release
        // decrement orders its writes before the reads below, as in
        // build_symbol_sdf_parallel.  On a miss the field is built from
        // the one decode.  Either part empty publishes nothing (the
        // synchronous load reports it)
        coroutine::Task decode_symbol_atlas(Publisher<AssetPreload::SymbolAtlas> out, std::string path,
                                            int in_flight) {
            LoadTimer timer("preload symbol atlas ", path.c_str());
            std::error_code ec;
            if (!std::filesystem::exists(path, ec))
                co_return;
            AssetPreload::SymbolAtlas result;
            if (symbol_sdf_cache_fresh(path)) {
                coroutine::Nursery image;
                image.soon([](matrix<RGBA8Unorm_sRGB>* image, std::string const* path) -> coroutine::Task {
                    LoadTimer timer("preload symbol atlas image ", path->c_str());
                    try {
                        *image = from_png(StringView(path->c_str()));
                    } catch (...) {
                    }
                    co_return;
                }(&result.image, &path));
                {
                    LoadTimer timer("preload symbol field ", path.c_str());
                    try {
                        result.field = co_await symbol_sdf_for_atlas_parallel(path);
                    } catch (...) {
                    }
                }
                [[maybe_unused]] std::ptrdiff_t cancelled = co_await image.join();
            } else {
                try {
                    result.image = from_png(StringView(path.c_str()));
                    LoadTimer timer("preload symbol field (build) ", path.c_str());
                    result.field = co_await symbol_sdf_for_atlas_parallel(path, &result.image, in_flight);
                } catch (...) {
                }
            }
            if (result.image.minor() && result.field.image.minor())
                out.value = std::move(result);
            co_return;
        }

    } // namespace

    void AssetPreload::image(std::filesystem::path const& path, bool premultiplied) {
        auto key = std::make_pair(path.string(), premultiplied);
        if (_images.contains(key))
            return;
        auto slot = std::make_shared<Slot<StampedImage>>();
        _images.emplace(key, slot);
        _scope->soon(decode_image(Publisher(std::move(slot)), key.first, premultiplied));
    }

    void AssetPreload::model(std::filesystem::path const& path) {
        std::string key = path.string();
        if (_models.contains(key))
            return;
        auto slot = std::make_shared<Slot<StampedModel>>();
        _models.emplace(key, slot);
        _scope->soon(decode_model(Publisher(std::move(slot)), key));
    }

    void AssetPreload::symbol_atlas(std::filesystem::path const& path) {
        std::string key = path.string();
        if (_symbol_atlases.contains(key))
            return;
        auto slot = std::make_shared<Slot<SymbolAtlas>>();
        _symbol_atlases.emplace(key, slot);
        _scope->soon(decode_symbol_atlas(Publisher(std::move(slot)), key, 0));
    }

    std::shared_ptr<AssetPreload::Slot<AssetPreload::SymbolAtlas>>
    AssetPreload::symbol_atlas_detached(std::filesystem::path const& path, int in_flight) {
        auto slot = std::make_shared<Slot<SymbolAtlas>>();
        _scope->soon(decode_symbol_atlas(Publisher(slot), path.string(), in_flight));
        return slot;
    }

    namespace {
        template<typename Map, typename Key>
        auto take_from(Map& map, Key const& key) -> decltype(map.begin()->second->take()) {
            auto it = map.find(key);
            if (it == map.end())
                return std::nullopt;
            auto slot = std::move(it->second);
            map.erase(it);
            return slot->take();
        }
    }

    std::filesystem::file_time_type AssetPreload::stamp_of(std::filesystem::path const& path) {
        std::error_code ec;
        const auto stamp = std::filesystem::last_write_time(path, ec);
        return ec ? std::filesystem::file_time_type::min() : stamp;
    }

    std::optional<matrix<RGBA8Unorm_sRGB>> AssetPreload::take_image(std::filesystem::path const& path, bool premultiplied) {
        std::optional<StampedImage> stamped = take_from(_images, std::make_pair(path.string(), premultiplied));
        if (!stamped || (stamp_of(path) != stamped->stamp))
            return std::nullopt;    // not decoded, or rewritten since it was
        return std::move(stamped->image);
    }

    void AssetPreload::stamps_of(std::filesystem::path const& path, std::filesystem::file_time_type out[2]) {
        std::filesystem::path bin = path;
        bin.replace_extension(".bin");
        out[0] = stamp_of(path);
        out[1] = stamp_of(bin);
    }

    std::optional<gltf::Model> AssetPreload::take_model(std::filesystem::path const& path) {
        std::optional<StampedModel> stamped = take_from(_models, path.string());
        if (!stamped)
            return std::nullopt;
        std::filesystem::file_time_type now[2];
        stamps_of(path, now);
        if ((now[0] != stamped->stamps[0]) || (now[1] != stamped->stamps[1]))
            return std::nullopt;    // rewritten since it was read
        return std::move(stamped->model);
    }

    std::optional<AssetPreload::SymbolAtlas> AssetPreload::take_symbol_atlas(std::filesystem::path const& path) {
        return take_from(_symbol_atlases, path.string());
    }

    void AssetPreload::wait() {
        for (auto& [key, slot] : _images)
            slot->wait();
        for (auto& [key, slot] : _models)
            slot->wait();
        for (auto& [key, slot] : _symbol_atlases)
            slot->wait();
    }

    // A preloaded image is the synchronous decode; a missing file takes as
    // nullopt (the synchronous path reports it); an unrequested asset is
    // nullopt at once; a take consumes the request.  The takes come after
    // the scope's join, so none of them blocks this test's worker (a
    // take before then would wait on a condition variable, holding a
    // pool thread the decode may need)
    define_test("asset_preload") {
        const std::filesystem::path white = "white.png";
        const bool have_white = std::filesystem::exists(white);
        coroutine::Nursery scope;
        AssetPreload preload(&scope);
        if (have_white)
            preload.image(white, true);
        preload.image("no_such_asset_preload_test.png", false);
        [[maybe_unused]] std::ptrdiff_t cancelled = co_await scope.join();
        require(cancelled == 0);
        if (have_white) {
            auto image = preload.take_image(white, true);
            require(image.has_value());
            matrix<RGBA8Unorm_sRGB> direct = from_png(StringView(white.c_str()));
            multiply_alpha_inplace(direct);
            require(image->minor() == direct.minor() && image->major() == direct.major());
            for (std::size_t y = 0; y != direct.minor(); ++y)
                require(std::memcmp(&(*image)[(ptrdiff_t)y, 0], &direct[(ptrdiff_t)y, 0],
                                   direct.major() * sizeof(RGBA8Unorm_sRGB)) == 0);
            require(!preload.take_image(white, true).has_value());
        }
        require(!preload.take_image("no_such_asset_preload_test.png", false).has_value());
        require(!preload.take_model("never_requested.gltf").has_value());
        co_return;
    };

    // A preloaded model is given only while its file is as it was read:
    // rewritten since (a newer modification time), the take is empty and
    // the caller reads the file itself.  A damaged image publishes
    // nothing rather than aborting
    define_test("asset_preload_model_stamp") {
        char pattern[] = "/tmp/wry-preload-test-XXXXXX";
        char* made = mkdtemp(pattern);
        require(made);
        const std::filesystem::path directory(made);
        const std::filesystem::path file = directory / "triangle.gltf";
        auto write = [&] {
            // one triangle, its positions in a data URI
            const char text[] =
                "{\"asset\":{\"version\":\"2.0\"},\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
                "\"buffers\":[{\"byteLength\":36,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA\"}],"
                "\"bufferViews\":[{\"buffer\":0,\"byteLength\":36}],"
                "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]}";
            FILE* f = std::fopen(file.c_str(), "wb");
            require(f);
            require(std::fwrite(text, 1, sizeof(text) - 1, f) == sizeof(text) - 1);
            require(std::fclose(f) == 0);
        };
        write();
        {
            coroutine::Nursery scope;
            AssetPreload preload(&scope);
            preload.model(file);
            [[maybe_unused]] std::ptrdiff_t cancelled = co_await scope.join();
            std::optional<gltf::Model> model = preload.take_model(file);
            require(model.has_value());
            require(model->vertices.size() == 3 && model->indices.size() == 3);
            require(!preload.take_model(file).has_value());     // consumed
        }
        {
            coroutine::Nursery scope;
            AssetPreload preload(&scope);
            preload.model(file);
            [[maybe_unused]] std::ptrdiff_t cancelled = co_await scope.join();
            // the same bytes, a later time
            std::error_code ec;
            const auto before = std::filesystem::last_write_time(file, ec);
            write();
            std::filesystem::last_write_time(file, before + std::chrono::seconds(5), ec);
            require(!ec);
            require(!preload.take_model(file).has_value());
        }
        {
            // A file named .png that is not one: nothing is published
            // (and nothing aborts); the taker's own load reports it
            const std::filesystem::path bad = directory / "bad.png";
            FILE* f = std::fopen(bad.c_str(), "wb");
            require(f);
            require(std::fwrite("not a png", 1, 9, f) == 9);
            require(std::fclose(f) == 0);
            coroutine::Nursery scope;
            AssetPreload preload(&scope);
            preload.image(bad, false);
            [[maybe_unused]] std::ptrdiff_t cancelled = co_await scope.join();
            require(!preload.take_image(bad, false).has_value());
            std::string why;
            require(!try_from_png(bad.c_str(), &why).has_value());
            require(!why.empty());
        }
        std::error_code ec;
        std::filesystem::remove_all(directory, ec);
        co_return;
    };

} // namespace wry
