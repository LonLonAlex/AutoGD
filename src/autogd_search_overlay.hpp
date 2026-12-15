#pragma once

#include <Geode/Geode.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

#include "mod/config.hpp"
#include "mod/dp_bridge.hpp"
#include "mod/repair.hpp"

namespace autogd_search_overlay {

#if defined(__ANDROID__)
// Read-only snapshots of the native solver state. This deliberately does not
// change search control or any on-screen UI.
inline void logAndroidSolverState() {
    const bool sessionActive =
        p1::g_started && p1::g_cfg.dpSolve && !p1::g_sessionOver;

    static bool wasActive = false;
    static auto lastLog = std::chrono::steady_clock::time_point{};

    const auto now = std::chrono::steady_clock::now();
    const bool stateChanged = sessionActive != wasActive;
    if (!stateChanged && (!sessionActive ||
        (lastLog.time_since_epoch().count() != 0 &&
         now - lastLog < std::chrono::seconds(2)))) {
        return;
    }

    lastLog = now;
    wasActive = sessionActive;

    const auto progress = dpbridge::progress();
    std::string phaseName;
    double phaseSeconds = 0.0;
    const bool phaseActive = p1::phase::current(phaseName, phaseSeconds);
    if (!phaseActive) phaseName = "(none)";

    geode::log::info(
        "AutoGD Android solver: active={} started={} sessionOver={} paused={} "
        "dpRunning={} dpFinished={} dpJobInFlight={} deep={} recordAttempt={} "
        "recordKind={} sectionActive={} sectionDepth={}/{} "
        "progressRunning={} tick={} from={} horizon={} alive={} "
        "phaseActive={} phase=\"{}\" phaseSeconds={:.2f}",
        sessionActive,
        p1::g_started,
        p1::g_sessionOver,
        p1::g_paused,
        p1::dpsolve::g_running,
        p1::dpsolve::g_finished,
        p1::dpsolve::jobInFlight(),
        p1::dpsolve::g_deepActive,
        p1::dpsolve::g_recordAttempt,
        static_cast<int>(p1::dpsolve::g_recordKind),
        p1::secsolve::g_active,
        p1::secsolve::g_depth,
        p1::secsolve::g_horizon,
        progress.running,
        progress.tick,
        progress.from,
        progress.horizon,
        progress.alive,
        phaseActive,
        phaseName,
        phaseSeconds
    );
}
#endif

inline geode::Label* label(cocos2d::CCNode* root, const char* id) {
    if (!root) return nullptr;
    return static_cast<geode::Label*>(root->getChildByID(id));
}

inline geode::Label* makeLabel(
    cocos2d::CCNode* root,
    const char* id,
    const char* value,
    float scale,
    cocos2d::CCPoint position
) {
    auto* out = geode::Label::create(
        std::string(value), geode::ZStringView("bigFont.fnt")
    );
    if (!out) return nullptr;
    out->setID(id);
    out->setAnchorPoint({0.5f, 0.5f});
    out->setScale(scale);
    out->setPosition(position);
    out->setColor(cocos2d::ccColor3B{255, 255, 255});
    root->addChild(out, 10);
    return out;
}

inline void addProgressBar(
    cocos2d::CCNode* root,
    const char* borderId,
    const char* interiorId,
    const char* fillId,
    float x,
    float y,
    float width,
    float height,
    float border
) {
    using namespace cocos2d;

    auto* frame = CCLayerColor::create(
        ccColor4B{255, 255, 255, 255}, width, height
    );
    auto* interior = CCLayerColor::create(
        ccColor4B{0, 0, 0, 255},
        width - border * 2.0f,
        height - border * 2.0f
    );
    auto* fill = CCLayerColor::create(
        ccColor4B{255, 255, 255, 255},
        1.0f,
        height - border * 2.0f
    );

    if (!frame || !interior || !fill) return;

    frame->setID(borderId);
    frame->setPosition({x, y});
    root->addChild(frame, 2);

    interior->setID(interiorId);
    interior->setPosition({x + border, y + border});
    root->addChild(interior, 3);

    fill->setID(fillId);
    fill->setPosition({x + border, y + border});
    fill->setVisible(false);
    root->addChild(fill, 4);
}

// Called from GDSolver's GJBaseGameLayer::update hook. This is the actual
// loading screen used by classic levels; keep it on the scene parent so it
// remains visible while the game layer is hidden during the native solver.
inline void update(cocos2d::CCNode* gameLayer) {
#if defined(__ANDROID__)
    logAndroidSolverState();
#endif
    using namespace cocos2d;

    auto* parent = gameLayer ? gameLayer->getParent() : nullptr;
    if (!parent) return;

    auto* root = parent->getChildByID("autogd-native-search-overlay");
    const bool active = p1::showingSolve();

    if (!active) {
        if (root) root->setVisible(false);
        return;
    }

    if (!root) {
        const auto winSize = CCDirector::sharedDirector()->getWinSize();
        constexpr int overlayBaseZ = 1 << 20;

        root = CCNode::create();
        if (!root) return;
        root->setID("autogd-native-search-overlay");
        root->setPosition(CCPointZero);
        root->setContentSize(winSize);
        parent->addChild(root, overlayBaseZ);

        // Full-screen black background.
        auto* background = CCLayerColor::create(
            ccColor4B{0, 0, 0, 255}, winSize.width, winSize.height
        );
        if (background) {
            background->setID("autogd-loading-background");
            background->setPosition(CCPointZero);
            root->addChild(background, 0);
        }

        // Layout proportions match the supplied 16:9 reference image.
        const float centerX = winSize.width * 0.5f;
        makeLabel(
            root, "autogd-release-title", "AutoGDAI", 1.35f,
            {centerX, winSize.height * 0.885f}
        );
        makeLabel(
            root, "autogd-ai-readiness", "AI READINESS-0%", 1.08f,
            {centerX, winSize.height * 0.575f}
        );
        makeLabel(
            root, "autogd-loading-level", "LOADING LEVEL-0%", 1.08f,
            {centerX, winSize.height * 0.322f}
        );

        const float barWidth = winSize.width * 0.71f;
        const float barHeight = std::max(28.0f, winSize.height * 0.103f);
        const float border = std::max(2.0f, winSize.height * 0.0055f);
        const float barX = (winSize.width - barWidth) * 0.5f;

        addProgressBar(
            root,
            "autogd-readiness-border",
            "autogd-readiness-interior",
            "autogd-readiness-fill",
            barX, winSize.height * 0.46f - barHeight * 0.5f,
            barWidth, barHeight, border
        );
        addProgressBar(
            root,
            "autogd-loading-border",
            "autogd-loading-interior",
            "autogd-loading-fill",
            barX, winSize.height * 0.20f - barHeight * 0.5f,
            barWidth, barHeight, border
        );
    }

    root->setVisible(true);

    const auto progress = dpbridge::progress();
    const double safeLevelLength = PlayLayer::get()
        ? std::max(0.0, static_cast<double>(PlayLayer::get()->m_levelLength))
        : 0.0;
    const double levelX = static_cast<double>(p1::g_hudVerifiedX);
    const double readinessFraction = safeLevelLength > 1.0
        ? std::clamp(levelX / safeLevelLength, 0.0, 1.0) : 0.0;

    double loadingFraction = 0.0;
    const long long tick = progress.tick;
    const long long tickFrom = progress.from;
    const long long tickHorizon = progress.horizon;
    const long long totalTicks = std::max<long long>(0, tickHorizon - tickFrom);
    if (progress.running && totalTicks > 0) {
        loadingFraction = std::clamp(
            static_cast<double>(std::max<long long>(0, tick - tickFrom)) /
                static_cast<double>(totalTicks),
            0.0, 1.0
        );
    }

    if (auto* readiness = label(root, "autogd-ai-readiness")) {
        const auto text = fmt::format(
            "AI READINESS-{}%",
            static_cast<int>(std::lround(readinessFraction * 100.0))
        );
        readiness->setString(text.c_str());
    }
    if (auto* loading = label(root, "autogd-loading-level")) {
        const auto text = fmt::format(
            "LOADING LEVEL-{}%",
            static_cast<int>(std::lround(loadingFraction * 100.0))
        );
        loading->setString(text.c_str());
    }

    const auto updateFill = [root](const char* fillId,
                                   const char* interiorId,
                                   double fraction) {
        auto* fill = static_cast<CCLayerColor*>(root->getChildByID(fillId));
        auto* interior = static_cast<CCLayerColor*>(root->getChildByID(interiorId));
        if (!fill || !interior) return;

        const auto size = interior->getContentSize();
        fill->setContentSize({
            size.width * static_cast<float>(fraction),
            size.height
        });
        fill->setVisible(fraction > 0.0);
    };

    updateFill("autogd-readiness-fill", "autogd-readiness-interior",
               readinessFraction);
    updateFill("autogd-loading-fill", "autogd-loading-interior",
               loadingFraction);
}

} // namespace autogd_search_overlay
