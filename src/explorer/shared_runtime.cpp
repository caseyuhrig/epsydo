#include "explorer/shared_runtime.hpp"

#include "ui/filament_helpers.hpp"
#include "media/image_io.hpp"
#include "core/settings.hpp"
#include "explorer/explorer_window.hpp"

#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/Texture.h>

#include <stdexcept>
#include <utility>

namespace {

constexpr uint8_t IMAGE_MATERIAL[] = {
#include "image_material.inc"
};

constexpr uint8_t THUMB_GRID_MATERIAL[] = {
#include "thumb_grid_material.inc"
};

constexpr uint8_t STAR_MATERIAL[] = {
#include "star_material.inc"
};

constexpr uint8_t HUD_MATERIAL[] = {
#include "hud_material.inc"
};

constexpr uint8_t UI_MATERIAL[] = {
#include "ui_material.inc"
};

}  // namespace

SharedRuntime::~SharedRuntime() {
    destroy();
}

ExplorerWindow* SharedRuntime::findWindow(const WindowId id) const {
    if (id == INVALID_WINDOW_ID) return nullptr;
    for (const auto& wp : windows) {
        if (wp && wp->windowId == id && !wp->closeRequested) {
            return wp.get();
        }
    }
    return nullptr;
}

void SharedRuntime::setAudioHoverVolume(const int volumePercent) {
    const int clamped = std::clamp(volumePercent, 0, 100);
    if (clamped == audioHoverVolume && !audioHoverVolumeDirty) return;
    audioHoverVolume = clamped;
    audioHoverVolumeDirty = true;
    audioHoverVolumeChangedAt = std::chrono::steady_clock::now();
}

void SharedRuntime::flushAudioHoverVolumeIfDue(const bool force) {
    if (!audioHoverVolumeDirty) return;
    if (!force) {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - audioHoverVolumeChangedAt).count();
        if (elapsedMs < 350) return;
    }
    audioHoverVolumeDirty = false;
    SettingsStore::saveAudioHoverVolume(audioHoverVolume);
}

void SharedRuntime::initEngineAndMaterials() {
    audioHoverVolume = SettingsStore::loadAudioHoverVolume();
    audioHoverVolumeDirty = false;
    mediaArt.setTmdbApiKey(SettingsStore::loadTmdbApiKey());
    mediaArt.start();

    engine = filament::Engine::Builder()
            .backend(filament::Engine::Backend::VULKAN)
            .build();
    if (engine == nullptr) {
        throw std::runtime_error("Filament Vulkan engine could not be started");
    }
    log("Filament Vulkan engine initialized");

    imageMaterial = filament::Material::Builder()
            .package(IMAGE_MATERIAL, sizeof(IMAGE_MATERIAL))
            .build(*engine);
    thumbMaterial = filament::Material::Builder()
            .package(THUMB_GRID_MATERIAL, sizeof(THUMB_GRID_MATERIAL))
            .build(*engine);
    starMaterial = filament::Material::Builder()
            .package(STAR_MATERIAL, sizeof(STAR_MATERIAL))
            .build(*engine);
    hudMaterial = filament::Material::Builder()
            .package(HUD_MATERIAL, sizeof(HUD_MATERIAL))
            .build(*engine);
    uiMaterial = filament::Material::Builder()
            .package(UI_MATERIAL, sizeof(UI_MATERIAL))
            .build(*engine);
}

int SharedRuntime::uploadUiIconRgba(const std::string& key, const platform::RgbaBitmap& bmp) {
    if (uiIconArrayTexture == nullptr || engine == nullptr) return -1;
    if (bmp.width <= 0 || bmp.height <= 0 || bmp.rgba.empty()) return -1;
    if (const auto it = navIconKeyToLayer.find(key); it != navIconKeyToLayer.end()) {
        return it->second;
    }
    if (nextUiIconLayer >= static_cast<int>(UI_ICON_SLOTS)) {
        return -1;
    }
    std::vector<uint8_t> sized;
    if (bmp.width == UI_ICON_TEX_DIM && bmp.height == UI_ICON_TEX_DIM) {
        sized = bmp.rgba;
    } else {
        sized = resizeRgbaSrgb(bmp.rgba.data(), bmp.width, bmp.height, UI_ICON_TEX_DIM, UI_ICON_TEX_DIM);
    }
    if (sized.size() != static_cast<size_t>(UI_ICON_TEX_DIM) * static_cast<size_t>(UI_ICON_TEX_DIM) * 4u) {
        return -1;
    }

    const int layer = nextUiIconLayer++;
    uiIconArrayTexture->setImage(*engine, 0,
            0, 0, static_cast<uint32_t>(layer),
            static_cast<uint32_t>(UI_ICON_TEX_DIM),
            static_cast<uint32_t>(UI_ICON_TEX_DIM),
            1,
            pixelBufferFromVector(std::move(sized),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    navIconKeyToLayer[key] = layer;
    return layer;
}

int SharedRuntime::getOrLoadNavIconLayer(const platform::NavNode& node) {
    const std::string key = !node.iconKey.empty() ? node.iconKey : ("node:" + std::to_string(node.id));
    if (const auto it = navIconKeyToLayer.find(key); it != navIconKeyToLayer.end()) {
        return it->second;
    }
    const platform::RgbaBitmap bmp = platform::extractNavNodeIconRgba(node, UI_ICON_TEX_DIM);
    return uploadUiIconRgba(key, bmp);
}

int SharedRuntime::getOrLoadFolderIconLayer(const std::filesystem::path& dir) {
    if (dir.empty()) return defaultFolderIconLayer;
    const std::string key = "tabdir:" + utf8FromPath(dir);
    if (const auto it = navIconKeyToLayer.find(key); it != navIconKeyToLayer.end()) {
        return it->second;
    }
    const platform::PathIconResult res = platform::extractPathIconRgba(dir, /*isDirectory=*/true, UI_ICON_TEX_DIM);
    if (res.isCustom && !res.bitmap.rgba.empty()) {
        const int layer = uploadUiIconRgba(key, res.bitmap);
        if (layer >= 0) return layer;
    }
    navIconKeyToLayer[key] = defaultFolderIconLayer;
    return defaultFolderIconLayer;
}

void SharedRuntime::ensureTemplateNavTreeLoaded() {
    if (navInitialized) return;
    navInitialized = true;
    templateNavRoots.clear();

    std::vector<platform::NavNode> roots = platform::loadRootNavNodes();
    templateNavRoots.reserve(roots.size());
    for (platform::NavNode& r : roots) {
        NavTreeItem item;
        item.node = std::move(r);
        item.depth = 0;
        getOrLoadNavIconLayer(item.node);
        if (defaultFolderIconLayer < 0 && !item.node.fsPath.empty()) {
            defaultFolderIconLayer = getOrLoadNavIconLayer(item.node);
        }
        const bool autoExpand = item.node.isHomeRoot ||
                item.node.label == "This PC" ||
                item.node.label == "Computer";
        if (autoExpand && item.node.hasChildren) {
            std::vector<platform::NavNode> kids = platform::loadChildNavNodes(item.node);
            item.childrenLoaded = true;
            item.expanded = !kids.empty();
            item.children.reserve(kids.size());
            for (platform::NavNode& k : kids) {
                NavTreeItem child;
                child.node = std::move(k);
                child.depth = 1;
                getOrLoadNavIconLayer(child.node);
                item.children.push_back(std::move(child));
            }
        }
        templateNavRoots.push_back(std::move(item));
    }
    log("Loaded Windows Shell Namespace tree: roots=" + std::to_string(templateNavRoots.size()));
}

namespace {

bool erasePinnedNavItem(std::vector<NavTreeItem>& items, const platform::NavNode& target) {
    bool removedAny = false;
    for (auto it = items.begin(); it != items.end(); ) {
        const bool sameNode = it->node.isPinned && (
                (target.id != 0 && it->node.id == target.id) ||
                (!target.opaqueId.empty() && it->node.opaqueId == target.opaqueId) ||
                (!target.fsPath.empty() && !it->node.fsPath.empty() && pathsEqual(it->node.fsPath, target.fsPath)));
        if (sameNode) {
            it = items.erase(it);
            removedAny = true;
            continue;
        }
        if (erasePinnedNavItem(it->children, target)) {
            removedAny = true;
            if (it->children.empty() && it->childrenLoaded && !it->node.isHomeRoot) {
                it->node.hasChildren = false;
                it->expanded = false;
            }
        }
        ++it;
    }
    return removedAny;
}

}  // namespace

void SharedRuntime::removePinnedNavNode(const platform::NavNode& target) {
    erasePinnedNavItem(templateNavRoots, target);
    auto updateWindow = [&](ExplorerWindow* w) {
        if (w == nullptr) return;
        if (erasePinnedNavItem(w->navRoots, target)) {
            if (w->explorerState.hovered.nodeId == target.id) {
                w->explorerState.hovered = {};
            }
            if (w->explorerPressedHit.nodeId == target.id) {
                w->explorerPressedHit = {};
                w->explorerState.pressed = {};
            }
            w->navRowsCacheDirty = true;
            w->uiDirty = true;
            w->needsRender = true;
        }
    };
    for (auto& w : windows) {
        updateWindow(w.get());
    }
    updateWindow(spareWindow.get());
}

void SharedRuntime::ensureUiSharedInitialized(const float dpi) {
    if (engine == nullptr) return;
    if (uiIconArrayTexture == nullptr) {
        uiIconArrayTexture = filament::Texture::Builder()
                .width(UI_ICON_TEX_DIM)
                .height(UI_ICON_TEX_DIM)
                .depth(UI_ICON_SLOTS)
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
                .format(filament::Texture::InternalFormat::RGBA8)
                .build(*engine);
        uiIconArrayTexture->setImage(*engine, 0, 0, 0, 0, UI_ICON_TEX_DIM, UI_ICON_TEX_DIM, 1,
                pixelBufferFromVector(
                        std::vector<uint8_t>(static_cast<size_t>(UI_ICON_TEX_DIM) * UI_ICON_TEX_DIM * 4u, 0),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    }
    (void)getOrCreateUiFont(dpi);
    ensureTemplateNavTreeLoaded();
    engine->flush();
}

SharedRuntime::DpiFontEntry& SharedRuntime::getOrCreateUiFont(const float dpi) {
    const int dpiKey = quantizeUiDpi(dpi);
    auto [it, inserted] = uiFontsByDpi.try_emplace(dpiKey);
    DpiFontEntry& entry = it->second;
    if (inserted || !entry.atlas.isValid()) {
        entry.dpi = static_cast<float>(dpiKey) / 100.0f;
        entry.uploadedGen = 0;
        entry.atlas.build(
                platform::defaultUiFontPath(),
                entry.dpi,
                platform::defaultUiIconFontPath(),
                platform::defaultUiFallbackFontPaths(),
                platform::defaultUiBoldFontPath());
    }
    syncUiFontEntryTexture(entry);
    return entry;
}

void SharedRuntime::syncUiFontEntryTexture(DpiFontEntry& entry) {
    if (engine == nullptr || !entry.atlas.isValid()) return;
    const uint64_t gen = entry.atlas.atlasGeneration();
    const uint32_t w = static_cast<uint32_t>(entry.atlas.atlasWidth());
    const uint32_t h = static_cast<uint32_t>(entry.atlas.atlasHeight());
    if (w == 0 || h == 0 || entry.atlas.atlasR8().empty()) return;
    if (entry.texture != nullptr && entry.uploadedGen == gen &&
        entry.textureWidth == w && entry.textureHeight == h) {
        return;
    }

    if (entry.texture == nullptr || entry.textureWidth != w || entry.textureHeight != h) {
        if (entry.texture != nullptr) {
            // Retire without stalling the GPU; destroyed in SharedRuntime::destroy().
            retiredUiFontTextures.push_back(entry.texture);
        }
        entry.texture = filament::Texture::Builder()
                .width(w)
                .height(h)
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::R8)
                .build(*engine);
        entry.textureWidth = w;
        entry.textureHeight = h;
    }

    entry.texture->setImage(*engine, 0,
            pixelBufferFromVector(std::vector<uint8_t>(entry.atlas.atlasR8()),
                    filament::Texture::Format::R, filament::Texture::Type::UBYTE));
    entry.uploadedGen = gen;
}

void SharedRuntime::destroy() {
    mediaArt.requestStop();
    flushAudioHoverVolumeIfDue(/*force=*/true);
    pendingTearOff.reset();
    pendingDock.reset();
    pendingOpenImage.reset();
    pendingNewExplorer.reset();
    if (spareWindow) {
        spareWindow->destroy();
        spareWindow.reset();
    }
    for (auto& w : windows) {
        if (w) w->destroy();
    }
    windows.clear();
    mediaArt.stop();

    if (engine != nullptr) {
        engine->flushAndWait();
        for (auto& [dpiKey, entry] : uiFontsByDpi) {
            if (entry.texture != nullptr) {
                engine->destroy(entry.texture);
                entry.texture = nullptr;
            }
        }
        uiFontsByDpi.clear();
        for (filament::Texture* tex : retiredUiFontTextures) {
            if (tex != nullptr) {
                engine->destroy(tex);
            }
        }
        retiredUiFontTextures.clear();
        if (uiIconArrayTexture != nullptr) {
            engine->destroy(uiIconArrayTexture);
            uiIconArrayTexture = nullptr;
        }
        if (uiMaterial != nullptr) {
            engine->destroy(uiMaterial);
            uiMaterial = nullptr;
        }
        if (hudMaterial != nullptr) {
            engine->destroy(hudMaterial);
            hudMaterial = nullptr;
        }
        if (starMaterial != nullptr) {
            engine->destroy(starMaterial);
            starMaterial = nullptr;
        }
        if (thumbMaterial != nullptr) {
            engine->destroy(thumbMaterial);
            thumbMaterial = nullptr;
        }
        if (imageMaterial != nullptr) {
            engine->destroy(imageMaterial);
            imageMaterial = nullptr;
        }
        filament::Engine::destroy(&engine);
        engine = nullptr;
    }
}
