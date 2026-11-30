#pragma once

#include <Geode/Geode.hpp>
#include <algorithm>
#include <chrono>
#include <string>

#include "mod/config.hpp"
#include "mod/dp_bridge.hpp"
#include "mod/repair.hpp"

namespace autogd_search_overlay {

inline geode::Label* label(cocos2d::CCNode* root, const char* id) {
    if (!root) return nullptr;
    return static_cast<geode::Label*>(root->getChildByID(id));
}

inline geode::Label* makeLabel(
    cocos2d::CCNode* root,
    const char* id,
    const char* value,
    const char* font,
    float scale,
    cocos2d::CCPoint position,
    cocos2d::ccColor3B color
) {
    auto* out = geode::Label::create(std::string(value), geode::ZStringView(font));
    if (!out) return nullptr;
    out->setID(id);
    out->setAnchorPoint({0.5f, 0.5f});
    out->setScale(scale);
    out->setPosition(position);
    out->setColor(color);
    root->addChild(out, 10);
    return out;
}

// Called from GDSolver's GJBaseGameLayer::update hook, at the same frame
// boundary where its own search HUD used to be updated. Do not move this back
// to PlayLayer::postUpdate: native fast batches can run a long time before it.
inline void update(cocos2d::CCNode* gameLayer) {
    using namespace cocos2d;

    auto* parent = gameLayer ? gameLayer->getParent() : nullptr;
    if (!parent) return;

    auto* root = parent->getChildByID("autogd-native-search-overlay");
    const bool active = p1::showingSolve();

    if (!active) {
        if (root) root->setVisible(false);
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    static auto startedAt = std::chrono::steady_clock::time_point{};
    static CCNode* lastParent = nullptr;
    if (lastParent != parent || startedAt.time_since_epoch().count() == 0) {
        lastParent = parent;
        startedAt = now;
    }

    const auto winSize = CCDirector::sharedDirector()->getWinSize();
    const float panelWidth = std::min(560.0f, std::max(220.0f, winSize.width - 48.0f));
    const float panelHeight = std::max(170.0f, std::min(220.0f, winSize.height * 0.30f));
    const float panelX = (winSize.width - panelWidth) * 0.5f;
    const float panelY = winSize.height * 0.13f;
    const float centerX = winSize.width * 0.5f;

    if (!root) {
        root = CCNode::create();
        if (!root) return;
        root->setID("autogd-native-search-overlay");
        root->setPosition(CCPointZero);
        root->setContentSize(winSize);
        // Same scene-parent overlay strategy as GDsolver's working HUD.
        parent->addChild(root, 1 << 20);

        auto* panel = CCLayerColor::create(
            ccColor4B{12, 17, 27, 238}, panelWidth, panelHeight
        );
        if (panel) {
            panel->setID("autogd-search-panel");
            panel->setPosition({panelX, panelY});
            root->addChild(panel, 1);
        }

        auto* accent = CCLayerColor::create(
            ccColor4B{64, 148, 255, 255}, panelWidth, 3.0f
        );
        if (accent) {
            accent->setPosition({panelX, panelY + panelHeight - 3.0f});
            root->addChild(accent, 2);
        }

        makeLabel(root, "autogd-search-title", "AUTOGD", "bigFont.fnt", 0.82f,
                  {centerX, winSize.height * 0.70f}, ccColor3B{235, 242, 255});
        makeLabel(root, "autogd-search-heading", "SEARCHING FOR A COMPLETE ROUTE",
                  "bigFont.fnt", 0.62f,
                  {centerX, winSize.height * 0.60f}, ccColor3B{255, 255, 255});
        makeLabel(root, "autogd-search-subtitle",
                  "THE LEVEL WILL START WHEN A ROUTE IS READY",
                  "chatFont.fnt", 0.48f,
                  {centerX, winSize.height * 0.535f}, ccColor3B{155, 170, 192});

        makeLabel(root, "autogd-search-time", "SEARCH TIME: 0 SEC",
                  "chatFont.fnt", 0.54f,
                  {centerX, panelY + panelHeight - 23.0f}, ccColor3B{205, 218, 238});
        makeLabel(root, "autogd-search-phase", "ITERATION 0  |  STARTING",
                  "chatFont.fnt", 0.48f,
                  {centerX, panelY + panelHeight - 49.0f}, ccColor3B{245, 248, 255});
        makeLabel(root, "autogd-level-progress-label", "LEVEL VERIFIED 0.0%  |  X 0 / 0",
                  "chatFont.fnt", 0.43f,
                  {centerX, panelY + panelHeight - 77.0f}, ccColor3B{150, 218, 180});
        makeLabel(root, "autogd-search-progress-label", "SEARCH 0.0%  |  TICK 0 / 0",
                  "chatFont.fnt", 0.43f,
                  {centerX, panelY + panelHeight - 119.0f}, ccColor3B{145, 190, 255});
        makeLabel(root, "autogd-search-details", "ACTIVE STATES: 0  |  ANCHOR: 0",
                  "chatFont.fnt", 0.40f,
                  {centerX, panelY + 15.0f}, ccColor3B{150, 164, 184});

        const float barWidth = panelWidth - 56.0f;
        const float barX = panelX + (panelWidth - barWidth) * 0.5f;
        auto addBar = [&](const char* id, ccColor4B color, float y, float initialWidth) {
            auto* bar = CCLayerColor::create(color, initialWidth, 7.0f);
            if (!bar) return static_cast<CCLayerColor*>(nullptr);
            bar->setID(id);
            bar->setPosition({barX, y});
            root->addChild(bar, 3);
            return bar;
        };
        addBar("autogd-level-track", ccColor4B{38, 51, 65, 255},
               panelY + panelHeight - 95.0f, barWidth);
        addBar("autogd-level-fill", ccColor4B{75, 190, 132, 255},
               panelY + panelHeight - 95.0f, 1.0f);
        addBar("autogd-search-track", ccColor4B{38, 51, 65, 255},
               panelY + panelHeight - 137.0f, barWidth);
        addBar("autogd-search-fill", ccColor4B{75, 151, 255, 255},
               panelY + panelHeight - 137.0f, 1.0f);
    }

    root->setVisible(true);

    const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
        now - startedAt
    ).count();
    if (auto* time = label(root, "autogd-search-time")) {
        const auto text = fmt::format("SEARCH TIME: {} SEC", elapsed);
        time->setString(text.c_str());
    }

    const auto progress = dpbridge::progress();
    const double safeLevelLength = PlayLayer::get()
        ? std::max(0.0, static_cast<double>(PlayLayer::get()->m_levelLength))
        : 0.0;
    const double levelX = static_cast<double>(p1::g_hudVerifiedX);
    const double levelFraction = safeLevelLength > 1.0
        ? std::clamp(levelX / safeLevelLength, 0.0, 1.0) : 0.0;

    double searchFraction = 0.0;
    const long long tick = progress.tick;
    const long long tickFrom = progress.from;
    const long long tickHorizon = progress.horizon;
    const long long totalTicks = std::max<long long>(0, tickHorizon - tickFrom);
    if (progress.running && totalTicks > 0) {
        searchFraction = std::clamp(
            static_cast<double>(std::max<long long>(0, tick - tickFrom)) /
                static_cast<double>(totalTicks),
            0.0, 1.0
        );
    }

    std::string phase = p1::g_hudPhase;
    if (phase.empty()) {
        if (progress.running) phase = "SEARCHING";
        else if (p1::dpsolve::jobInFlight()) phase = "REPAIR / RE-ANCHOR";
        else phase = "VERIFYING ROUTE";
    }
    if (auto* state = label(root, "autogd-search-phase")) {
        const auto text = fmt::format("ITERATION {}  |  {}",
                                      p1::g_hudIter, phase);
        state->setString(text.c_str());
    }
    if (auto* level = label(root, "autogd-level-progress-label")) {
        const auto text = fmt::format("LEVEL VERIFIED {:5.1f}%  |  X {:.0f} / {:.0f}",
                                      levelFraction * 100.0, levelX, safeLevelLength);
        level->setString(text.c_str());
    }
    if (auto* search = label(root, "autogd-search-progress-label")) {
        if (tickHorizon > tickFrom) {
            const auto text = fmt::format("SEARCH {:5.1f}%  |  TICK {} / {}",
                                          searchFraction * 100.0, tick, tickHorizon);
            search->setString(text.c_str());
        } else if (p1::dpsolve::jobInFlight()) {
            const auto text = fmt::format("REPAIR ROUND {}  |  ANCHOR {}",
                                          p1::dpsolve::g_iter, p1::g_hudAnchorT);
            search->setString(text.c_str());
        } else {
            search->setString("VERIFYING ROUTE");
        }
    }
    if (auto* details = label(root, "autogd-search-details")) {
        const auto text = fmt::format(
            "ACTIVE STATES: {}  |  ANCHOR: {}  |  DEEPEST TICK: {}",
            progress.alive, p1::g_hudAnchorT, p1::dpsolve::g_bestDeath
        );
        details->setString(text.c_str());
    }

    const float barWidth = panelWidth - 56.0f;
    if (auto* fill = static_cast<CCLayerColor*>(root->getChildByID("autogd-level-fill"))) {
        fill->setContentSize({barWidth * static_cast<float>(levelFraction), 7.0f});
    }
    if (auto* fill = static_cast<CCLayerColor*>(root->getChildByID("autogd-search-fill"))) {
        fill->setContentSize({barWidth * static_cast<float>(searchFraction), 7.0f});
    }
}

} // namespace autogd_search_overlay
