#include "explorer/hover_preview_player.hpp"
#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <utility>

bool HoverPreviewPlayer::adjustAudioVolume(const float vol01) {
    if (!active_ || !isAudio_ || !stream_) return false;
    stream_->setVolume(vol01);
    return true;
}

bool HoverPreviewPlayer::stop() {
    const bool wasVisual = active_ && hasFrame_;
    if (stream_) {
        stream_->stop();
        stream_.reset();
    }
    pending_ = false;
    active_ = false;
    hasFrame_ = false;
    isAudio_ = false;
    fileIndex_ = SIZE_MAX;
    path_.clear();
    frameW_ = 0;
    frameH_ = 0;
    return wasVisual;
}

void HoverPreviewPlayer::updateTarget(ExplorerWindow& app, const int hitIndex) {
    if (!app.thumbnailMode || app.modals.openDropdown() != ExplorerDropdownKind::None ||
        app.overlays.blocksHoverPreview(app) ||
        app.tabDragging || app.tearOffDragActive ||
        app.navSplitterDragging || app.navScrollbarDragging || app.gridScrollbarDragging ||
        hitIndex < 0) {
        if (isBusy()) app.thumbGrid.stopVideoPreview();
        return;
    }
    int curSX = 0, curSY = 0;
    if (!platform::cursorScreenPos(curSX, curSY) ||
        !app.windowHost.isSlotTopmostAtScreenPoint(app.activeSlot, curSX, curSY)) {
        if (isBusy()) app.thumbGrid.stopVideoPreview();
        return;
    }
    const size_t idx = static_cast<size_t>(hitIndex);
    if (idx >= app.thumbFiles.size() || app.isThumbDirectory(idx)) {
        if (isBusy()) app.thumbGrid.stopVideoPreview();
        return;
    }
    const bool isVid = isSupportedVideoExtension(app.thumbFiles[idx]);
    const bool isAud = !isVid && isSupportedAudioExtension(app.thumbFiles[idx]);
    if (!isVid && !isAud) {
        if (isBusy()) app.thumbGrid.stopVideoPreview();
        return;
    }
    // Don't start video hover playback on tiles currently showing a vertical movie/show poster.
    // Non-movie videos (including generated clips with their own embedded frame) keep playing on hover.
    if (isVid && app.useMoviePosters) {
        if (const auto slotIt = app.thumbFileToSlot.find(idx); slotIt != app.thumbFileToSlot.end()) {
            const ThumbGpuSlot& gs = app.thumbGpuSlots[slotIt->second];
            if (gs.occupied && gs.folderGeneration == app.thumbFolderGen && gs.isMoviePoster) {
                if (isBusy()) app.thumbGrid.stopVideoPreview();
                return;
            }
        }
    }
    // Only play audible audio previews while the epsydo window is focused.
    if (isAud && (app.activeWindow() == nullptr ||
            glfwGetWindowAttrib(app.activeWindow(), GLFW_FOCUSED) != GLFW_TRUE)) {
        if (isBusy()) app.thumbGrid.stopVideoPreview();
        return;
    }
    if (isBusy() && fileIndex_ == idx && path_ == app.thumbFiles[idx]) {
        return;
    }
    app.thumbGrid.stopVideoPreview();
    pending_ = true;
    isAudio_ = isAud;
    fileIndex_ = idx;
    path_ = app.thumbFiles[idx];
    hoverStartTime_ = std::chrono::steady_clock::now();
}

void HoverPreviewPlayer::tick(ExplorerWindow& app) {
    if (app.shared != nullptr) {
        app.shared->flushAudioHoverVolumeIfDue(/*force=*/false);
    }
    if (!app.thumbnailMode || app.modals.openDropdown() != ExplorerDropdownKind::None ||
        app.overlays.blocksHoverPreview(app) ||
        app.tabDragging || app.tearOffDragActive ||
        app.navSplitterDragging || app.navScrollbarDragging || app.gridScrollbarDragging) {
        if (isBusy()) app.thumbGrid.stopVideoPreview();
        return;
    }
    if (isBusy()) {
        int curSX = 0, curSY = 0, curCX = 0, curCY = 0;
        if (!platform::cursorScreenPos(curSX, curSY) ||
            !app.windowHost.isSlotTopmostAtScreenPoint(app.activeSlot, curSX, curSY) ||
            !app.windowHost.screenToClient(app.activeSlot, curSX, curSY, curCX, curCY)) {
            app.thumbGrid.stopVideoPreview();
            return;
        }
        const ExplorerHitResult uiHit = hitTestExplorerUi(
                app.explorerRegions, app.explorerState, static_cast<float>(curCX), static_cast<float>(curCY));
        const int hit = (uiHit.action == ExplorerActionId::GridArea) ? app.thumbGrid.hitTest(curCX, curCY) : -1;
        updateTarget(app, hit);
        if (!isBusy()) {
            return;
        }
    }

    if (pending_) {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - hoverStartTime_).count();
        const int64_t dwellMs = isAudio_ ? 220 : 180;
        if (elapsedMs < dwellMs) return;

        bool started = false;
        if (isAudio_) {
            auto stream = std::make_unique<media::AudioPreviewStream>();
            const float vol01 = (app.shared != nullptr)
                    ? (static_cast<float>(app.shared->audioHoverVolume) / 100.0f)
                    : (static_cast<float>(SettingsConfig::kDefaultAudioHoverVolume) / 100.0f);
            if (stream->start(path_, /*frameDim=*/384, /*fps=*/30, vol01)) {
                stream_ = std::move(stream);
                started = true;
            }
        } else {
            const int maxDim = ThumbCache::MAX_THUMB_DIM;
            int targetW = maxDim & ~1;
            int targetH = std::max(32, ((maxDim * 9) / 16) & ~1);
            if (const auto slotIt = app.thumbFileToSlot.find(fileIndex_); slotIt != app.thumbFileToSlot.end()) {
                const ThumbGpuSlot& gs = app.thumbGpuSlots[slotIt->second];
                if (gs.isFullFrameThumb && gs.width > 0 && gs.height > 0) {
                    const double scale = std::min(1.0,
                            static_cast<double>(maxDim) / static_cast<double>(std::max(gs.width, gs.height)));
                    targetW = std::clamp(static_cast<int>(std::lround(gs.width * scale)) & ~1, 32, ThumbCache::MAX_THUMB_DIM);
                    targetH = std::clamp(static_cast<int>(std::lround(gs.height * scale)) & ~1, 32, ThumbCache::MAX_THUMB_DIM);
                }
            }
            auto stream = std::make_unique<media::VideoPreviewStream>();
            if (stream->start(path_, targetW, targetH, 24)) {
                stream_ = std::move(stream);
                started = true;
            }
        }
        if (started) {
            pending_ = false;
            active_ = true;
            hasFrame_ = false;
        } else {
            app.thumbGrid.stopVideoPreview();
        }
        return;
    }

    if (active_) {
        if (!stream_) {
            app.thumbGrid.stopVideoPreview();
            return;
        }
        int fw = 0, fh = 0;
        if (stream_->takeLatestFrame(frameScratch_, fw, fh)) {
            if (app.thumbArrayTexture != nullptr &&
                fw > 0 && fh > 0 &&
                fw <= ThumbCache::MAX_THUMB_DIM && fh <= ThumbCache::MAX_THUMB_DIM) {
                auto mips = ThumbCache::buildMipChain(
                        frameScratch_.data(), fw, fh,
                        /*opaqueEdgeClamp=*/!isAudio_);
                const size_t uploadLevels = std::min<size_t>(mips.size(), THUMB_TEXTURE_MIP_LEVELS);
                for (uint8_t level = 0; level < uploadLevels; level++) {
                    ThumbMipLevel& m = mips[level];
                    if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
                    app.thumbArrayTexture->setImage(*app.engine, level,
                            0, 0, THUMB_VIDEO_PREVIEW_LAYER,
                            static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                            pixelBufferFromVector(std::move(m.rgba),
                                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
                }
                if (!hasFrame_ || frameW_ != fw || frameH_ != fh) {
                    hasFrame_ = true;
                    frameW_ = fw;
                    frameH_ = fh;
                    app.thumbGridDirty = true;
                }
                app.needsRender = true;
            }
        } else if (!stream_->isRunning()) {
            app.thumbGrid.stopVideoPreview();
        }
    }
}
