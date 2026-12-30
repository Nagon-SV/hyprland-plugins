#include "BarPassElement.hpp"
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include "barDeco.hpp"

using namespace Render::GL;

CBarPassElement::CBarPassElement(const CBarPassElement::SBarData& data_) : data(data_) {
    ;
}

std::vector<UP<IPassElement>> CBarPassElement::draw(Render::CRenderContext& ctx) {
    data.deco->renderPass(ctx, ctx.m_data.pMonitor.lock(), data.a);
    return {};
}

bool CBarPassElement::needsLiveBlur(Render::CRenderContext&) {
    static auto PENABLEBLURGLOBAL = CConfigValue<Config::BOOL>("decoration:blur:enabled");

    CHyprColor  color = data.deco->m_bForcedBarColor.value_or(CHyprColor{static_cast<uint64_t>(g_pGlobalState->config.barColor->value())});
    color.a *= data.a;
    const bool SHOULDBLUR = g_pGlobalState->config.barBlur->value() && *PENABLEBLURGLOBAL && color.a < 1.F;

    return SHOULDBLUR;
}

bool CBarPassElement::undiscardable(Render::CRenderContext& ctx) {
    const auto& MODIF = ctx.m_data.renderModif;
    // With a render modifier (e.g. an overview plugin), the damage pass is
    // computed in unscaled workspace coordinates and may clip the bar. renderPass
    // draws with its own full damage then, so the element must not be discarded.
    return MODIF.enabled && !MODIF.modifs.empty();
}

std::optional<CBox> CBarPassElement::boundingBox(Render::CRenderContext& ctx) {
    const auto& MODIF = ctx.m_data.renderModif;
    if (MODIF.enabled && !MODIF.modifs.empty() && ctx.m_data.pMonitor)
        return CBox{{}, ctx.m_data.pMonitor->m_size};

    // Temporary fix: expand the bar bb a bit, otherwise occlusion gets too aggressive.
    return data.deco->assignedBoxGlobal().translate(-ctx.m_data.pMonitor->m_position).expand(10);
}

bool CBarPassElement::needsPrecomputeBlur(Render::CRenderContext&) {
    return false;
}
