#include "barDeco.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/ViewHitTester.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/helpers/MiscFunctions.hpp>
#include <hyprland/src/keybinds/Manager.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/config/ConfigManager.hpp>
#include <hyprland/src/config/shared/animation/AnimationTree.hpp>
#include <hyprland/src/config/shared/parserUtils/ParserUtils.hpp>
#include <hyprland/src/config/supplementary/executor/Executor.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/animation/AnimationManager.hpp>
#include <hyprland/src/protocols/LayerShell.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprutils/utils/ScopeGuard.hpp>

#include "globals.hpp"
#include "BarPassElement.hpp"

#include <hyprgraphics/image/Image.hpp>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>

using namespace Render::GL;

namespace {
    std::string toLower(std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        return s;
    }

    std::vector<std::filesystem::path> xdgDataDirs() {
        std::vector<std::filesystem::path> out;

        const char* xdgHome = std::getenv("XDG_DATA_HOME");
        const char* home    = std::getenv("HOME");
        if (xdgHome && *xdgHome)
            out.emplace_back(xdgHome);
        else if (home && *home)
            out.emplace_back(std::string(home) + "/.local/share");

        const char* xdgDirs = std::getenv("XDG_DATA_DIRS");
        const std::string DIRS = (xdgDirs && *xdgDirs) ? xdgDirs : "/usr/local/share:/usr/share";
        size_t            pos  = 0;
        while (pos <= DIRS.size()) {
            const auto NEXT = DIRS.find(':', pos);
            const auto PART = DIRS.substr(pos, NEXT == std::string::npos ? std::string::npos : NEXT - pos);
            if (!PART.empty())
                out.emplace_back(PART);
            if (NEXT == std::string::npos)
                break;
            pos = NEXT + 1;
        }

        if (home && *home)
            out.emplace_back(std::string(home) + "/.local/share/flatpak/exports/share");
        out.emplace_back("/var/lib/flatpak/exports/share");

        return out;
    }

    struct SDesktopEntry {
        std::string icon;
        std::string startupWMClass;
        std::string name;
        std::string exec;
    };

    bool parseDesktopFile(const std::filesystem::path& path, SDesktopEntry& entry) {
        std::ifstream file(path);
        if (!file)
            return false;

        bool        inMain = false;
        std::string line;
        while (std::getline(file, line)) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.empty() || line[0] == '#')
                continue;
            if (line[0] == '[') {
                inMain = line == "[Desktop Entry]";
                continue;
            }
            if (!inMain)
                continue;

            const auto EQ = line.find('=');
            if (EQ == std::string::npos)
                continue;

            const auto KEY = line.substr(0, EQ);
            const auto VAL = line.substr(EQ + 1);
            if (KEY == "Icon")
                entry.icon = VAL;
            else if (KEY == "StartupWMClass")
                entry.startupWMClass = VAL;
            else if (KEY == "Name" && entry.name.empty())
                entry.name = VAL;
            else if (KEY == "Exec")
                entry.exec = VAL;
        }

        return !entry.icon.empty();
    }

    std::string desktopFileStem(const std::filesystem::path& path) {
        auto name = path.filename().string();
        if (name.ends_with(".desktop"))
            name.resize(name.size() - 8);
        return name;
    }

    std::string execBasename(const std::string& exec) {
        auto name = exec;
        if (const auto SPACE = name.find(' '); SPACE != std::string::npos)
            name.resize(SPACE);
        if (const auto SLASH = name.find_last_of('/'); SLASH != std::string::npos)
            name = name.substr(SLASH + 1);
        return name;
    }

    bool fileExists(const std::filesystem::path& path) {
        std::error_code ec;
        return std::filesystem::is_regular_file(path, ec);
    }

    std::string findIconFile(const std::string& iconName) {
        if (iconName.empty())
            return "";

        const std::filesystem::path GIVEN(iconName);
        if (GIVEN.is_absolute() && fileExists(GIVEN))
            return GIVEN.string();

        std::vector<std::filesystem::path> roots;
        const char*                        home = std::getenv("HOME");
        if (home && *home) {
            roots.emplace_back(std::string(home) + "/.local/share/icons");
            roots.emplace_back(std::string(home) + "/.icons");
        }
        for (const auto& dir : xdgDataDirs())
            roots.emplace_back(dir / "icons");

        static const std::vector<std::string> THEMES = {"hicolor", "breeze-dark", "breeze", "Adwaita", "Papirus-Dark", "Papirus"};
        static const std::vector<std::string> SIZES  = {"512", "256", "128", "96", "64", "48", "32", "24", "22", "16", "scalable"};
        static const std::vector<std::string> EXTS   = {".png", ".svg"};

        std::error_code ec;
        for (const auto& root : roots) {
            for (const auto& theme : THEMES) {
                const auto THEMEDIR = root / theme;
                if (!std::filesystem::is_directory(THEMEDIR, ec))
                    continue;

                for (const auto& size : SIZES) {
                    for (const auto& ext : EXTS) {
                        const auto FILE = iconName + ext;
                        const std::vector<std::filesystem::path> CANDIDATES = {
                            size == "scalable" ? THEMEDIR / "scalable" / "apps" / FILE : THEMEDIR / (size + "x" + size) / "apps" / FILE,
                            THEMEDIR / "apps" / size / FILE,
                            THEMEDIR / size / "apps" / FILE,
                        };
                        for (const auto& candidate : CANDIDATES) {
                            if (fileExists(candidate))
                                return candidate.string();
                        }
                    }
                }

                for (const auto& ext : EXTS) {
                    const auto FILE = iconName + ext;
                    if (fileExists(THEMEDIR / "apps" / FILE))
                        return (THEMEDIR / "apps" / FILE).string();
                    if (fileExists(THEMEDIR / FILE))
                        return (THEMEDIR / FILE).string();
                }
            }
        }

        for (const auto& ext : EXTS) {
            const auto FILE = std::filesystem::path("/usr/share/pixmaps") / (iconName + ext);
            if (fileExists(FILE))
                return FILE.string();
        }

        return "";
    }

    std::string resolveAppIconPath(const std::string& appID) {
        if (appID.empty())
            return "";

        const auto WANT = toLower(appID);

        std::string bestIcon;
        int         bestScore = 0;

        for (const auto& dir : xdgDataDirs()) {
            const auto      APPDIR = dir / "applications";
            std::error_code ec;
            if (!std::filesystem::is_directory(APPDIR, ec))
                continue;

            for (const auto& entry : std::filesystem::directory_iterator(APPDIR, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec)
                    break;
                if (!entry.is_regular_file(ec) || entry.path().extension() != ".desktop")
                    continue;

                SDesktopEntry desktop;
                if (!parseDesktopFile(entry.path(), desktop))
                    continue;

                int score = 0;
                if (toLower(desktopFileStem(entry.path())) == WANT)
                    score = 100;
                else if (!desktop.startupWMClass.empty() && toLower(desktop.startupWMClass) == WANT)
                    score = 90;
                else if (!desktop.exec.empty() && toLower(execBasename(desktop.exec)) == WANT)
                    score = 80;
                else if (toLower(desktop.name) == WANT)
                    score = 10;

                if (score > bestScore) {
                    bestScore = score;
                    bestIcon  = desktop.icon;
                }
            }
        }

        if (bestIcon.empty())
            bestIcon = appID;

        auto path = findIconFile(bestIcon);
        if (path.empty())
            path = findIconFile("application-x-executable");
        return path;
    }
}

static CHyprColor configColor(Config::INTEGER color) {
    return CHyprColor{sc<uint64_t>(color)};
}

void SBarDrawTransform::apply(CBox& box) const {
    if (!active)
        return;

    modif.applyToBox(box);
    box.round();
}

int SBarDrawTransform::round(int radius) const {
    if (!active)
        return radius;

    return sc<int>(std::round(radius * scale));
}

CHyprBar::CHyprBar(PHLWINDOW pWindow) : IHyprWindowDecoration(pWindow) {
    m_pWindow = pWindow;

    const auto PMONITOR         = pWindow->m_monitor.lock();
    PMONITOR->m_scheduledRecalc = true;

    // button events
    m_pMouseButtonCallback = Event::bus()->m_events.input.mouse.button.listen([&](IPointer::SButtonEvent e, Event::SCallbackInfo& info) { onMouseButton(info, e); });
    m_pTouchDownCallback   = Event::bus()->m_events.input.touch.down.listen([&](ITouch::SDownEvent e, Event::SCallbackInfo& info) { onTouchDown(info, e); });
    m_pTouchUpCallback     = Event::bus()->m_events.input.touch.up.listen([&](ITouch::SUpEvent e, Event::SCallbackInfo& info) { onTouchUp(info, e); });

    // move events
    m_pTouchMoveCallback = Event::bus()->m_events.input.touch.motion.listen([&](ITouch::SMotionEvent e, Event::SCallbackInfo& info) { onTouchMove(info, e); });
    m_pMouseMoveCallback = Event::bus()->m_events.input.mouse.move.listen([&](Vector2D c, Event::SCallbackInfo& info) { onMouseMove(c); });

    Animation::mgr()->createAnimation(configColor(g_pGlobalState->config.barColor->value()), m_cRealBarColor, Config::animationTree()->getAnimationPropertyConfig("border"),
                                      pWindow, AVARDAMAGE_NONE);
    m_cRealBarColor->setUpdateCallback([&](auto) { damageEntire(); });

    ensureIconLoaded();
}

CHyprBar::~CHyprBar() {
    std::erase(g_pGlobalState->bars, m_self);
}

SDecorationPositioningInfo CHyprBar::getPositioningInfo() {
    const auto                 HEIGHT     = g_pGlobalState->config.barHeight->value();
    const auto                 ENABLED    = g_pGlobalState->config.enabled->value();
    const auto                 PRECEDENCE = g_pGlobalState->config.barPrecedenceOverBorder->value();

    SDecorationPositioningInfo info;
    info.policy         = m_hidden ? DECORATION_POSITION_ABSOLUTE : DECORATION_POSITION_STICKY;
    info.edges          = DECORATION_EDGE_TOP;
    info.priority       = PRECEDENCE ? 10005 : 5000;
    info.reserved       = true;
    info.desiredExtents = {{0, sc<int>(m_hidden || !ENABLED ? 0 : HEIGHT)}, {0, 0}};
    return info;
}

void CHyprBar::onPositioningReply(const SDecorationPositioningReply& reply) {
    if (reply.assignedGeometry.size() != m_bAssignedBox.size())
        m_bWindowSizeChanged = true;

    m_bAssignedBox = reply.assignedGeometry;
}

std::string CHyprBar::getDisplayName() {
    return "Hyprbar";
}

bool CHyprBar::inputIsValid() {
    if (!g_pGlobalState->config.enabled->value() || m_hidden)
        return false;

    if (g_pSeatManager->m_seatGrab && !g_pSeatManager->m_seatGrab->accepts(m_pWindow->wlSurface()->resource()))
        return false;

    const auto MOUSE    = g_pInputManager->getMouseCoordsInternal();
    auto       PMONITOR = Desktop::focusState()->monitor();

    if (!PMONITOR)
        return false;

    Desktop::CViewHitTester hitTester{*Desktop::viewState()};

    const auto              WINDOWATCURSOR = hitTester.windowAt(MOUSE, Desktop::View::RESERVED_EXTENTS | Desktop::View::INPUT_EXTENTS | Desktop::View::ALLOW_FLOATING);

    auto                    focusState = Desktop::focusState();
    auto                    window     = focusState->window();

    // The focused window's bar can sit under another window, and a press there
    // belongs to that window.
    if (WINDOWATCURSOR != m_pWindow && (m_pWindow != window || WINDOWATCURSOR))
        return false;

    PHLLS    foundSurface = nullptr;
    Vector2D surfaceCoords;

    // Check Top Layer
    hitTester.layerSurfaceAt(MOUSE, &PMONITOR->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_TOP], &surfaceCoords, &foundSurface);
    if (foundSurface)
        return false;

    // Check Overlay Layer
    hitTester.layerSurfaceAt(MOUSE, &PMONITOR->m_layerSurfaceLayers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY], &surfaceCoords, &foundSurface);
    if (foundSurface)
        return false;

    return true;
}

void CHyprBar::onMouseButton(Event::SCallbackInfo& info, IPointer::SButtonEvent e) {
    if (!inputIsValid())
        return;

    if (e.state != WL_POINTER_BUTTON_STATE_PRESSED) {
        handleUpEvent(info);
        return;
    }

    handleDownEvent(info, std::nullopt);
}

void CHyprBar::onTouchDown(Event::SCallbackInfo& info, ITouch::SDownEvent e) {
    // Don't do anything if you're already grabbed a window with another finger
    if (!inputIsValid() || e.touchID != 0)
        return;

    handleDownEvent(info, e);
}

void CHyprBar::onTouchUp(Event::SCallbackInfo& info, ITouch::SUpEvent e) {
    // A tap on a button, or a double tap, leaves no drag pending, and its press
    // was taken all the same: left armed, the bar would swallow the release of
    // the next mouse click in the window.
    if (!m_bTouchEv || e.touchID != m_touchId || !(m_bDragPending || m_bCancelledDown || m_bDraggingThis))
        return;

    handleUpEvent(info);
}

void CHyprBar::onMouseMove(Vector2D coords) {
    // track which caption button is hovered so its background can be highlighted
    updateButtonHoverState();

    // buttons_on_hover: the buttons only exist while the cursor is over the bar,
    // so the whole bar has to be redrawn as the cursor crosses its edge.
    if (g_pGlobalState->config.buttonsOnHover->value()) {
        const auto BOX     = assignedBoxGlobal();
        const auto COORDS  = cursorRelativeToBar();
        const bool HOVERED = VECINRECT(COORDS, 0, 0, BOX.w, BOX.h);
        if (HOVERED != m_bBarHovered) {
            m_bBarHovered = HOVERED;
            damageEntire();
        }
    }

    if (!m_bDragPending || m_bTouchEv || !validMapped(m_pWindow) || m_touchId != 0)
        return;

    m_bDragPending = false;
    handleMovement();
}

void CHyprBar::onTouchMove(Event::SCallbackInfo& info, ITouch::SMotionEvent e) {
    if (!m_bDragPending || !m_bTouchEv || !validMapped(m_pWindow) || e.touchID != m_touchId)
        return;

    if (!m_bDraggingThis) {
        // Initial setup for dragging a window.
        (void)Config::Actions::floatWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_ENABLE, m_pWindow.lock());
        // Pin it so you can change workspaces while dragging a window
        (void)Config::Actions::pinWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_ENABLE, m_pWindow.lock());

        g_layoutManager->beginDragTarget(m_pWindow.lock()->layoutTarget(), MBIND_MOVE);
        m_bDraggingThis = true;
    }
}

void CHyprBar::handleDownEvent(Event::SCallbackInfo& info, std::optional<ITouch::SDownEvent> touchEvent) {
    m_bTouchEv = touchEvent.has_value();
    if (m_bTouchEv)
        m_touchId = touchEvent.value().touchID;

    const auto PWINDOW = m_pWindow.lock();

    auto       COORDS = cursorRelativeToBar();
    if (m_bTouchEv) {
        ITouch::SDownEvent e        = touchEvent.value();
        PHLMONITOR         PMONITOR = nullptr;
        for (auto& m : State::monitorState()->monitors()) {
            if (m->m_name == (!e.device->m_boundOutput.empty() ? e.device->m_boundOutput : "")) {
                PMONITOR = m;
                break;
            }
        }
        PMONITOR = PMONITOR ? PMONITOR : Desktop::focusState()->monitor();
        COORDS   = Vector2D(PMONITOR->m_position.x + e.pos.x * PMONITOR->m_size.x, PMONITOR->m_position.y + e.pos.y * PMONITOR->m_size.y) - assignedBoxGlobal().pos();
    }

    const auto HEIGHT           = g_pGlobalState->config.barHeight->value();
    const auto BARBUTTONPADDING = g_pGlobalState->config.barButtonPadding->value();
    const auto BARPADDING       = g_pGlobalState->config.barPadding->value();
    const auto ALIGNBUTTONS     = g_pGlobalState->config.barButtonsAlignment->value();
    const auto ON_DOUBLE_CLICK  = g_pGlobalState->config.onDoubleClick->value();

    const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";

    // Hyprland measures its border resize band from the window's content, so for
    // a titled window the band sits under the bar and the edge above the bar
    // never resizes. A press in the band above the bar starts that resize here.
    if (!m_bTouchEv && startTopEdgeResize(info, PWINDOW, COORDS))
        return;

    if (!VECINRECT(COORDS, 0, 0, assignedBoxGlobal().w, HEIGHT - 1)) {

        if (m_bDraggingThis) {
            if (m_bTouchEv)
                (void)Config::Actions::floatWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_DISABLE);
            g_layoutManager->endDragTarget();
            LOG(Log::DEBUG, "[hyprbars] Dragging ended on {:x}", (uintptr_t)PWINDOW.get());
        }

        m_bDraggingThis = false;
        m_bDragPending  = false;
        m_bTouchEv      = false;
        return;
    }

    // don't swallow clicks meant for xdg popups (e.g. context menus) overlapping the bar
    if (PWINDOW->hasPopupAt(COORDS + assignedBoxGlobal().pos()))
        return;

    if (Desktop::focusState()->window() != PWINDOW)
        Desktop::focusState()->fullWindowFocus(PWINDOW, Desktop::FOCUS_REASON_CLICK);

    if (PWINDOW->isFloating())
        Desktop::windowState()->raise(PWINDOW);

    info.cancelled   = true;
    m_bCancelledDown = true;

    if (doButtonPress(BARPADDING, BARBUTTONPADDING, HEIGHT, COORDS, BUTTONSRIGHT))
        return;

    if (!ON_DOUBLE_CLICK.empty() &&
        std::chrono::duration_cast<std::chrono::milliseconds>(Time::steadyNow() - m_lastMouseDown).count() < 400 /* Arbitrary delay I found suitable */) {
        Config::Supplementary::executor()->spawn(ON_DOUBLE_CLICK);
        m_bDragPending = false;
    } else {
        m_lastMouseDown = Time::steadyNow();
        m_bDragPending  = true;
    }
}

bool CHyprBar::startTopEdgeResize(Event::SCallbackInfo& info, PHLWINDOW window, const Vector2D& coords) {
    static const auto RESIZEONBORDER = CConfigValue<Config::INTEGER>("general:resize_on_border");
    static const auto EXTENDGRAB     = CConfigValue<Config::INTEGER>("general:extend_border_grab_area");

    if (!*RESIZEONBORDER || !window || !window->isFloating() || Fullscreen::controller()->isFullscreen(window))
        return false;

    // The band runs from the top of the bar out over the border and the grab
    // area beyond it, across the bar's width and the grab area at its corners.
    const double GRAB  = window->presentation().borderSize() + *EXTENDGRAB;
    const double WIDTH = assignedBoxGlobal().w;
    if (coords.y >= 0 || coords.y < -GRAB || coords.x < -GRAB || coords.x >= WIDTH + GRAB)
        return false;

    if (Desktop::focusState()->window() != window)
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK);
    Desktop::windowState()->raise(window);

    g_layoutManager->beginDragTarget(window->layoutTarget(), MBIND_RESIZE);

    // The press never reaches Hyprland, so neither does the release: the up
    // handler ends the resize the way it ends a titlebar drag.
    info.cancelled   = true;
    m_bCancelledDown = true;
    m_bDraggingThis  = true;
    m_bDragPending   = false;
    return true;
}

void CHyprBar::handleUpEvent(Event::SCallbackInfo& info) {
    // Only the bar that took the press gets here, and its window can have lost
    // focus by the release, as one minimized from its own button has. The
    // release is still this bar's: left armed, it would swallow the release of
    // a later click in the window, and the app would see the button held down.
    if (m_bCancelledDown)
        info.cancelled = true;

    m_bCancelledDown = false;

    if (m_bDraggingThis) {
        g_layoutManager->endDragTarget();
        m_bDraggingThis = false;
        if (m_bTouchEv)
            (void)Config::Actions::floatWindow(Config::Actions::eTogglableAction::TOGGLE_ACTION_DISABLE);

        LOG(Log::DEBUG, "[hyprbars] Dragging ended on {:x}", (uintptr_t)m_pWindow.lock().get());
    }

    m_bDragPending = false;
    m_bTouchEv     = false;
    m_touchId      = 0;
}

void CHyprBar::handleMovement() {
    g_layoutManager->beginDragTarget(m_pWindow.lock()->layoutTarget(), MBIND_MOVE);
    m_bDraggingThis = true;
    LOG(Log::DEBUG, "[hyprbars] Dragging initiated on {:x}", (uintptr_t)m_pWindow.lock().get());
    return;
}

bool CHyprBar::doButtonPress(Config::INTEGER barPadding, Config::INTEGER barButtonPadding, Config::INTEGER barHeight, Vector2D COORDS, const bool BUTTONSRIGHT) {
    //check if on a button
    float offset = barPadding;

    for (auto& b : g_pGlobalState->buttons) {
        const auto BARBUF     = Vector2D{assignedBoxGlobal().w, sc<double>(barHeight)};
        Vector2D   currentPos = Vector2D{(BUTTONSRIGHT ? BARBUF.x - barButtonPadding - b.size - offset : offset), (BARBUF.y - b.size) / 2.0}.floor();

        if (VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + b.size + barButtonPadding, currentPos.y + b.size)) {
            // hit on close
            Config::Supplementary::executor()->spawn(b.cmd);
            return true;
        }

        offset += barButtonPadding + b.size;
    }
    return false;
}

void CHyprBar::renderBarTitle(const Vector2D& bufferSize, const float scale) {
    const auto COLORVAL         = g_pGlobalState->config.textColor->value();
    const auto SIZE             = g_pGlobalState->config.barTextSize->value();
    const auto WEIGHT           = g_pGlobalState->config.barTextWeight->value();
    const auto FONT             = g_pGlobalState->config.barTextFont->value();
    const auto ALIGN            = g_pGlobalState->config.barTextAlign->value();
    const auto BARPADDING       = g_pGlobalState->config.barPadding->value();
    const auto BARBUTTONPADDING = g_pGlobalState->config.barButtonPadding->value();

    float      buttonSizes = BARBUTTONPADDING;
    for (auto& b : g_pGlobalState->buttons) {
        buttonSizes += b.size + BARBUTTONPADDING;
    }

    const int  scaledSize        = std::round(SIZE * scale);
    const auto scaledButtonsSize = buttonSizes * scale;
    const auto scaledBarPadding  = BARPADDING * scale;

    const int  buttonSpace = sc<int>((BARPADDING + buttonSizes) * scale);
    const int  iconSpace   = (g_pGlobalState->config.barIconEnabled->value() && m_pIconTex) ?
          sc<int>((BARPADDING + g_pGlobalState->config.barIconSize->value() + 10) * scale) :
          0;
    const int  paddingTotal = ALIGN != "left" ? 2 * std::max(buttonSpace, iconSpace) : sc<int>(scaledBarPadding * 2 + scaledButtonsSize + iconSpace);
    const int  maxWidth     = std::clamp(sc<int>(bufferSize.x - paddingTotal), 0, INT_MAX);

    if (m_szLastTitle.empty() || maxWidth < 1) {
        m_pTextTex = nullptr;
        return;
    }

    const CHyprColor COLOR = m_bForcedTitleColor.value_or(configColor(COLORVAL));
    m_pTextTex             = g_pHyprRenderer->renderText(m_szLastTitle, COLOR, scaledSize, false, FONT, maxWidth, WEIGHT.m_value);
}

void CHyprBar::ensureIconLoaded() {
    if (m_bIconLoaded)
        return;
    m_bIconLoaded = true;

    if (!g_pGlobalState->config.barIconEnabled->value())
        return;

    if (!m_szForcedIcon.empty()) {
        // per-window icon from the hyprbars:icon rule (absolute path or icon name)
        m_szIconPath = findIconFile(m_szForcedIcon);
    } else {
        const auto PWINDOW = m_pWindow.lock();
        if (!PWINDOW)
            return;

        const auto APPID = PWINDOW->metadata().appID();
        if (APPID.empty())
            return;

        const auto IT = g_pGlobalState->iconPathCache.find(APPID);
        if (IT != g_pGlobalState->iconPathCache.end())
            m_szIconPath = IT->second;
        else {
            m_szIconPath                          = resolveAppIconPath(APPID);
            g_pGlobalState->iconPathCache[APPID] = m_szIconPath;
        }
    }

    if (m_szIconPath.empty())
        return;

    Hyprgraphics::CImage image(m_szIconPath, Vector2D{128, 128});
    if (!image.success())
        return;

    const auto SURFACE = image.cairoSurface();
    if (!SURFACE)
        return;

    m_pIconTex = g_pHyprRenderer->createTexture(SURFACE->cairo());
}

void CHyprBar::renderBarIcon(Render::CRenderContext& ctx, CBox* barBox, const float scale, const float a, const SBarDrawTransform& xf) {
    if (!m_pIconTex || !m_pIconTex->m_texID || !g_pGlobalState->config.barIconEnabled->value())
        return;

    const auto SIZE = g_pGlobalState->config.barIconSize->value() * scale;
    const auto PAD  = g_pGlobalState->config.barPadding->value() * scale;

    CBox       iconBox = {barBox->x + PAD, barBox->y + (barBox->h - SIZE) / 2.0, SIZE, SIZE};
    iconBox.round();
    xf.apply(iconBox);
    auto texData = CHyprOpenGLImpl::STextureRenderData{.a = a};
    if (xf.active)
        texData.damage = &xf.fullDamage;
    g_pHyprOpenGL->renderTexture(ctx, m_pIconTex, iconBox, texData);
}

size_t CHyprBar::getVisibleButtonCount(Config::INTEGER barButtonPadding, Config::INTEGER barPadding, const Vector2D& bufferSize, const float scale) {
    float  availableSpace = bufferSize.x - barPadding * scale * 2;
    size_t count          = 0;

    for (const auto& button : g_pGlobalState->buttons) {
        const float buttonSpace = (button.size + barButtonPadding) * scale;
        if (availableSpace >= buttonSpace) {
            count++;
            availableSpace -= buttonSpace;
        } else
            break;
    }

    return count;
}

void CHyprBar::renderBarButtons(Render::CRenderContext& ctx, CBox* barBox, const float scale, const float a, const SBarDrawTransform& xf) {
    if (m_bButtonsDirty)
        m_vButtonIconCache.clear();

    if (g_pGlobalState->config.buttonsOnHover->value() && !m_bBarHovered)
        return;

    const auto BARBUTTONPADDING = g_pGlobalState->config.barButtonPadding->value();
    const auto BARPADDING       = g_pGlobalState->config.barPadding->value();
    const auto ALIGNBUTTONS     = g_pGlobalState->config.barButtonsAlignment->value();
    const auto INACTIVECOLOR    = g_pGlobalState->config.inactiveButtonColor->value();

    const bool BUTTONSRIGHT    = ALIGNBUTTONS != "left";
    const auto visibleCount    = getVisibleButtonCount(BARBUTTONPADDING, BARPADDING, Vector2D{barBox->w, barBox->h}, scale);

    int        offset = BARPADDING * scale;
    for (size_t i = 0; i < visibleCount; ++i) {
        auto&      button           = g_pGlobalState->buttons[i];
        const auto scaledButtonSize = button.size * scale;
        const auto scaledButtonsPad = BARBUTTONPADDING * scale;

        auto       color = button.bgcol;

        const bool  HOVERED = (m_iButtonHoverState & (1u << i)) != 0;
        const float radius  = HOVERED ? (button.hoverRadius >= 0 ? button.hoverRadius : button.size / 2.0) :
                                        (button.radius >= 0 ? button.radius : button.size / 2.0);

        if (HOVERED && button.hoverBgCol)
            color = *button.hoverBgCol;

        if (INACTIVECOLOR > 0 && !HOVERED)
            color = m_bWindowHasFocus ? color : configColor(INACTIVECOLOR);

        color.a *= a;

        CBox buttonBox = {barBox->x + (BUTTONSRIGHT ? barBox->w - offset - scaledButtonSize : offset), barBox->y + (barBox->h - scaledButtonSize) / 2.0, scaledButtonSize,
                          scaledButtonSize};
        buttonBox.round();
        xf.apply(buttonBox);

        auto rectData = CHyprOpenGLImpl::SRectRenderData{.round = xf.round(sc<int>(std::round(radius * scale))), .roundingPower = 2.F};
        if (xf.active)
            rectData.damage = &xf.fullDamage;
        g_pHyprOpenGL->renderRect(ctx, buttonBox, color, rectData);

        offset += scaledButtonsPad + scaledButtonSize;
    }
}

void CHyprBar::renderBarButtonsText(Render::CRenderContext& ctx, CBox* barBox, const float scale, const float a, const SBarDrawTransform& xf) {
    if (g_pGlobalState->config.buttonsOnHover->value() && !m_bBarHovered)
        return;

    const auto BARBUTTONPADDING = g_pGlobalState->config.barButtonPadding->value();
    const auto BARPADDING       = g_pGlobalState->config.barPadding->value();
    const auto ALIGNBUTTONS     = g_pGlobalState->config.barButtonsAlignment->value();
    const auto ICONONHOVER      = g_pGlobalState->config.iconOnHover->value();

    const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";
    const auto visibleCount = getVisibleButtonCount(BARBUTTONPADDING, BARPADDING, Vector2D{barBox->w, barBox->h}, scale);

    if (m_vButtonIconCache.size() < g_pGlobalState->buttons.size())
        m_vButtonIconCache.resize(g_pGlobalState->buttons.size());

    int        offset = BARPADDING * scale;

    for (size_t i = 0; i < visibleCount; ++i) {
        auto&      button           = g_pGlobalState->buttons[i];
        auto&      cache            = m_vButtonIconCache[i];
        const auto scaledButtonSize = button.size * scale;
        const auto scaledButtonsPad = BARBUTTONPADDING * scale;

        const bool HOVERED = (m_iButtonHoverState & (1u << i)) != 0;
        const bool NEEDICON = !button.icon.empty() &&
            (!cache.tex || cache.tex->m_texID == 0 || std::abs(cache.scale - scale) > 1e-6 || cache.hovered != HOVERED);
        if (NEEDICON) {
            // each bar has its own button glyph textures: hovering one window does not affect the others
            auto       fgcol   = button.userfg ? button.fgcol : (button.bgcol.r + button.bgcol.g + button.bgcol.b < 1) ? CHyprColor(0xFFFFFFFF) : CHyprColor(0xFF000000);
            if (HOVERED && button.hoverFgCol)
                fgcol = *button.hoverFgCol;

            const float glyphSize = button.iconSize > 0 ? button.iconSize : button.size * 0.62;

            cache.tex =
                g_pHyprRenderer->renderText(button.icon, fgcol, std::round(glyphSize * scale), false, g_pGlobalState->config.barTextFont->value(), scaledButtonSize);
            cache.scale    = scale;
            cache.hovered  = HOVERED;
        }

        if (!cache.tex || cache.tex->m_texID == 0)
            continue;

        const auto iconX = barBox->x + (BUTTONSRIGHT ? barBox->width - offset - scaledButtonSize / 2.0 : offset + scaledButtonSize / 2.0) - cache.tex->m_size.x / 2.0;
        const auto iconY = barBox->y + barBox->height / 2.0 - cache.tex->m_size.y / 2.0;
        CBox       pos   = {iconX, iconY, cache.tex->m_size.x, cache.tex->m_size.y};
        pos.round(); // snap to whole pixels, otherwise the icon is sampled at a half-pixel offset and blurs
        xf.apply(pos);

        auto texData = CHyprOpenGLImpl::STextureRenderData{.a = a};
        if (xf.active)
            texData.damage = &xf.fullDamage;

        if (!ICONONHOVER || (ICONONHOVER && m_iButtonHoverState > 0))
            g_pHyprOpenGL->renderTexture(ctx, cache.tex, pos, texData);
        offset += scaledButtonsPad + scaledButtonSize;
    }
}

void CHyprBar::draw(Render::CRenderContext& ctx, PHLMONITOR monitor, const float& a, const Render::SWindowRenderPresentation& presentation) {
    const auto ENABLED = g_pGlobalState->config.enabled->value();

    if (m_bLastEnabledState != ENABLED) {
        m_bLastEnabledState = ENABLED;
        g_pDecorationPositioner->repositionDeco(this);
    }

    if (m_hidden || !validMapped(m_pWindow) || !ENABLED)
        return;

    const auto PWINDOW = m_pWindow.lock();

    if (!PWINDOW->m_ruleApplicator->decorate().valueOrDefault())
        return;

    auto data = CBarPassElement::SBarData{this, a};
    Render::IHyprRenderer::addPassElement(ctx, makeUnique<CBarPassElement>(data));
}

void CHyprBar::renderPass(Render::CRenderContext& ctx, PHLMONITOR pMonitor, const float& a) {
    const auto  PWINDOW = m_pWindow.lock();

    static auto PENABLEBLURGLOBAL = CConfigValue<Config::BOOL>("decoration:blur:enabled");
    const auto  BARCOLOR          = g_pGlobalState->config.barColor->value();
    const auto  HEIGHT            = g_pGlobalState->config.barHeight->value();
    const auto  PRECEDENCE        = g_pGlobalState->config.barPrecedenceOverBorder->value();
    const auto  ALIGNBUTTONS      = g_pGlobalState->config.barButtonsAlignment->value();
    const auto  ENABLETITLE       = g_pGlobalState->config.barTitleEnabled->value();
    const auto  ENABLEBLUR        = g_pGlobalState->config.barBlur->value();
    const auto  INACTIVECOLOR     = g_pGlobalState->config.inactiveButtonColor->value();

    if (INACTIVECOLOR > 0) {
        bool currentWindowFocus = PWINDOW == Desktop::focusState()->window();
        if (currentWindowFocus != m_bWindowHasFocus) {
            m_bWindowHasFocus = currentWindowFocus;
            m_bButtonsDirty   = true;
        }
    }

    const CHyprColor DEST_COLOR = m_bForcedBarColor.value_or(configColor(BARCOLOR));
    if (DEST_COLOR != m_cRealBarColor->goal())
        *m_cRealBarColor = DEST_COLOR;

    CHyprColor color = m_cRealBarColor->value();

    color.a *= a;
    const bool BUTTONSRIGHT = ALIGNBUTTONS != "left";

    if (HEIGHT < 1) {
        m_iLastHeight = HEIGHT;
        return;
    }

    const auto PWORKSPACE      = PWINDOW->m_workspace;
    const auto WORKSPACEOFFSET = PWORKSPACE && !(PWINDOW->m_state & Desktop::View::WINDOW_STATE_PINNED) ? PWORKSPACE->m_renderOffset->value() : Vector2D();

    const auto ROUNDING = PWINDOW->presentation().rounding() + (PRECEDENCE ? 0 : PWINDOW->presentation().borderSize());

    const auto scaledRounding = ROUNDING > 0 ? ROUNDING * pMonitor->m_scale - 2 /* idk why but otherwise it looks bad due to the gaps */ : 0;

    m_seExtents = {{0, sc<int>(HEIGHT)}, {}};

    const auto DECOBOX = assignedBoxGlobal();

    const auto BARBUF = DECOBOX.size() * pMonitor->m_scale;

    CBox       titleBarBox = {DECOBOX.x - pMonitor->m_position.x, DECOBOX.y - pMonitor->m_position.y, DECOBOX.w,
                              DECOBOX.h + ROUNDING * 3 /* to fill the bottom cuz we can't disable rounding there */};

    titleBarBox.translate(PWINDOW->presentation().floatingOffset()).scale(pMonitor->m_scale).round();

    if (titleBarBox.w < 1 || titleBarBox.h < 1)
        return;

    SBarDrawTransform xf;
    const auto&       CURRENT_MODIF = ctx.m_data.renderModif;
    xf.active                       = CURRENT_MODIF.enabled && !CURRENT_MODIF.modifs.empty();
    if (xf.active) {
        xf.modif = CURRENT_MODIF;
        xf.scale = xf.modif.combinedScale();
        xf.fullDamage = CBox{0, 0, pMonitor->m_transformedSize.x, pMonitor->m_transformedSize.y};
    }

    const bool SHOULDBLUR = !xf.active && ENABLEBLUR && *PENABLEBLURGLOBAL && color.a < 1.F;

    // Manual scissor/stencil do not understand renderModif. Bake the transform
    // into all boxes, radii and damage rectangles, draw with regular coordinates,
    // and restore the context for the next pass element afterwards.
    const auto SAVED_MODIF   = ctx.m_data.renderModif;
    const auto SAVED_CLIPBOX = ctx.m_data.clipBox;
    Hyprutils::Utils::CScopeGuard restoreContext([&] {
        ctx.m_data.renderModif = SAVED_MODIF;
        ctx.m_data.clipBox     = SAVED_CLIPBOX;
    });
    if (xf.active) {
        ctx.m_data.renderModif = {};
        ctx.m_data.clipBox     = {};
    }

    CBox drawTitleBarBox = titleBarBox;
    xf.apply(drawTitleBarBox);
    if (drawTitleBarBox.w < 1 || drawTitleBarBox.h < 1)
        return;

    g_pHyprOpenGL->scissor(ctx, drawTitleBarBox);

    if (ROUNDING) {
        // the +1 is a shit garbage temp fix until renderRect supports an alpha matte
        CBox windowBox = {PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x + PWINDOW->presentation().floatingOffset().x - pMonitor->m_position.x + 1,
                          PWINDOW->position(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y + PWINDOW->presentation().floatingOffset().y - pMonitor->m_position.y + 1,
                          PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).x - 2, PWINDOW->size(Desktop::View::IGeometric::GEOMETRIC_CURRENT).y - 2};

        if (windowBox.w < 1 || windowBox.h < 1)
            return;

        // the stencil write mask may have been left at 0 by an earlier pass (e.g. blur),
        // which would make both the clear and the window cutout below silently do nothing
        glStencilMask(0xFF);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);

        g_pHyprOpenGL->setCapStatus(GL_STENCIL_TEST, true);

        glStencilFunc(GL_ALWAYS, 1, -1);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);

        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);

        windowBox.translate(WORKSPACEOFFSET).scale(pMonitor->m_scale).round();
        xf.apply(windowBox);
        auto stencilData = CHyprOpenGLImpl::SRectRenderData{.round = xf.round(sc<int>(scaledRounding)),
                                                            .roundingPower = m_pWindow->presentation().roundingPower()};
        if (xf.active)
            stencilData.damage = &xf.fullDamage;
        g_pHyprOpenGL->renderRect(ctx, windowBox, CHyprColor(0, 0, 0, 0), stencilData);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        glStencilFunc(GL_NOTEQUAL, 1, -1);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    }

    if (SHOULDBLUR) {
        g_pHyprOpenGL->renderRect(ctx, drawTitleBarBox, color,
                                  CHyprOpenGLImpl::SRectRenderData{.round = sc<int>(scaledRounding), .roundingPower = m_pWindow->presentation().roundingPower(),
                                                                   .blur = true, .blurA = a});
    } else {
        auto barData = CHyprOpenGLImpl::SRectRenderData{.round = xf.round(sc<int>(scaledRounding)),
                                                        .roundingPower = m_pWindow->presentation().roundingPower()};
        if (xf.active)
            barData.damage = &xf.fullDamage;
        g_pHyprOpenGL->renderRect(ctx, drawTitleBarBox, color, barData);
    }

    // render title
    const int  SCALEDTEXTSIZE = std::round(g_pGlobalState->config.barTextSize->value() * pMonitor->m_scale);
    const auto TITLE          = m_forcedTitle.value_or(PWINDOW->metadata().title());
    if (ENABLETITLE &&
        (m_szLastTitle != TITLE || m_bWindowSizeChanged || !m_pTextTex || m_pTextTex->m_texID == 0 || m_bTitleColorChanged || m_iLastScaledTextSize != SCALEDTEXTSIZE)) {
        m_szLastTitle = TITLE;
        renderBarTitle(BARBUF, pMonitor->m_scale);
        m_iLastScaledTextSize = SCALEDTEXTSIZE;
    }

    if (ROUNDING) {
        // cleanup stencil
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        g_pHyprOpenGL->setCapStatus(GL_STENCIL_TEST, false);
        glStencilMask(-1);
        glStencilFunc(GL_ALWAYS, 1, 0xFF);
    }

    CBox textBox = {titleBarBox.x, titleBarBox.y, BARBUF.x, BARBUF.y};
    renderBarIcon(ctx, &textBox, pMonitor->m_scale, a, xf);
    if (ENABLETITLE && m_pTextTex) {
        const auto BARPADDING       = g_pGlobalState->config.barPadding->value();
        const auto BARBUTTONPADDING = g_pGlobalState->config.barButtonPadding->value();
        const auto ALIGN            = g_pGlobalState->config.barTextAlign->value();

        float      buttonSizes = BARBUTTONPADDING;
        for (auto& b : g_pGlobalState->buttons) {
            buttonSizes += b.size + BARBUTTONPADDING;
        }

        const auto scaledBorderSize  = PWINDOW->presentation().borderSize() * pMonitor->m_scale;
        const auto scaledButtonsSize = buttonSizes * pMonitor->m_scale;
        const auto scaledBarPadding  = BARPADDING * pMonitor->m_scale;
        const int  iconSpaceLeft     = (g_pGlobalState->config.barIconEnabled->value() && m_pIconTex) ?
                  sc<int>((g_pGlobalState->config.barIconSize->value() + 10) * pMonitor->m_scale) :
                  0;
        const auto xOffset           = ALIGN == "left" ? std::round(scaledBarPadding + (BUTTONSRIGHT ? iconSpaceLeft : scaledButtonsSize)) :
                                                         std::round(((BARBUF.x - scaledBorderSize) / 2.0 - m_pTextTex->m_size.x / 2.0));
        const auto yOffset           = std::round((BARBUF.y - m_pTextTex->m_size.y) / 2.0);
        CBox       titleBox          = {textBox.x + xOffset, textBox.y + yOffset, m_pTextTex->m_size.x, m_pTextTex->m_size.y};
        xf.apply(titleBox);

        auto titleData = CHyprOpenGLImpl::STextureRenderData{.a = a};
        if (xf.active)
            titleData.damage = &xf.fullDamage;
        g_pHyprOpenGL->renderTexture(ctx, m_pTextTex, titleBox, titleData);
    }

    renderBarButtons(ctx, &textBox, pMonitor->m_scale, a, xf);
    m_bButtonsDirty = false;

    g_pHyprOpenGL->scissor(ctx, nullptr);

    renderBarButtonsText(ctx, &textBox, pMonitor->m_scale, a, xf);

    m_bWindowSizeChanged = false;
    m_bTitleColorChanged = false;

    // dynamic updates change the extents
    if (m_iLastHeight != HEIGHT) {
        PWINDOW->layoutTarget()->recalc();
        m_iLastHeight = HEIGHT;
    }
}

eDecorationType CHyprBar::getDecorationType() {
    return DECORATION_CUSTOM;
}

void CHyprBar::updateWindow(PHLWINDOW pWindow) {
    damageEntire();
}

void CHyprBar::onConfigReloaded() {
    m_bButtonsDirty      = true;
    m_bTitleColorChanged = true;
    m_pTextTex           = nullptr;
    m_vButtonIconCache.clear();
    m_bIconLoaded        = false;
    m_pIconTex           = nullptr;
    m_szIconPath.clear();
    ensureIconLoaded();

    g_pDecorationPositioner->repositionDeco(this);
    damageEntire();
}

void CHyprBar::damageEntire() {
    g_pHyprRenderer->damageBox(assignedBoxGlobal());
}

Vector2D CHyprBar::cursorRelativeToBar() {
    return g_pInputManager->getMouseCoordsInternal() - assignedBoxGlobal().pos();
}

eDecorationLayer CHyprBar::getDecorationLayer() {
    return DECORATION_LAYER_UNDER;
}

uint64_t CHyprBar::getDecorationFlags() {
    return DECORATION_ALLOWS_MOUSE_INPUT | (g_pGlobalState->config.barPartOfWindow->value() ? DECORATION_PART_OF_MAIN_WINDOW : 0);
}

CBox CHyprBar::assignedBoxGlobal() {
    if (!validMapped(m_pWindow))
        return {};

    CBox box = m_bAssignedBox;
    box.translate(g_pDecorationPositioner->getEdgeDefinedPoint(DECORATION_EDGE_TOP, m_pWindow.lock()));

    const auto PWORKSPACE      = m_pWindow->m_workspace;
    const auto WORKSPACEOFFSET = PWORKSPACE && !(m_pWindow->m_state & Desktop::View::WINDOW_STATE_PINNED) ? PWORKSPACE->m_renderOffset->value() : Vector2D();

    return box.translate(WORKSPACEOFFSET);
}

PHLWINDOW CHyprBar::getOwner() {
    return m_pWindow.lock();
}

void CHyprBar::setTitle(std::optional<std::string> title) {
    m_forcedTitle = std::move(title);
    damageEntire();
}

void CHyprBar::updateRules() {
    const auto PWINDOW              = m_pWindow.lock();
    auto       prevHidden           = m_hidden;
    auto       prevForcedTitleColor = m_bForcedTitleColor;

    m_bForcedBarColor   = std::nullopt;
    m_bForcedTitleColor = std::nullopt;
    m_hidden            = false;

    if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pGlobalState->nobarRuleIdx))
        m_hidden = truthy(PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pGlobalState->nobarRuleIdx)->effect);
    if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pGlobalState->barColorRuleIdx))
        m_bForcedBarColor = CHyprColor(Config::ParserUtils::parseColor(PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pGlobalState->barColorRuleIdx)->effect).value_or(0));
    if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pGlobalState->titleColorRuleIdx))
        m_bForcedTitleColor = CHyprColor(Config::ParserUtils::parseColor(PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pGlobalState->titleColorRuleIdx)->effect).value_or(0));

    std::string forcedIcon;
    if (PWINDOW->m_ruleApplicator->m_otherProps.props.contains(g_pGlobalState->iconRuleIdx))
        forcedIcon = PWINDOW->m_ruleApplicator->m_otherProps.props.at(g_pGlobalState->iconRuleIdx)->effect;
    if (forcedIcon != m_szForcedIcon) {
        m_szForcedIcon = forcedIcon;
        m_bIconLoaded  = false;
        m_pIconTex     = nullptr;
        m_szIconPath.clear();
        ensureIconLoaded();
        damageEntire();
    }

    if (prevHidden != m_hidden)
        g_pDecorationPositioner->repositionDeco(this);
    if (prevForcedTitleColor != m_bForcedTitleColor)
        m_bTitleColorChanged = true;
}

void CHyprBar::updateButtonHoverState() {
    const auto BARPADDING       = g_pGlobalState->config.barPadding->value();
    const auto BARBUTTONPADDING = g_pGlobalState->config.barButtonPadding->value();
    const auto HEIGHT           = g_pGlobalState->config.barHeight->value();
    const auto ALIGNBUTTONS     = g_pGlobalState->config.barButtonsAlignment->value();
    const bool BUTTONSRIGHT     = ALIGNBUTTONS != "left";

    float      offset = BARPADDING;

    const auto COORDS = cursorRelativeToBar();
    const auto BARBUF = Vector2D{assignedBoxGlobal().w, sc<double>(HEIGHT)};

    unsigned int newState = 0;

    for (size_t i = 0; i < g_pGlobalState->buttons.size() && i < 32; ++i) {
        auto&      b          = g_pGlobalState->buttons[i];
        Vector2D   currentPos = Vector2D{(BUTTONSRIGHT ? BARBUF.x - BARBUTTONPADDING - b.size - offset : offset), (BARBUF.y - b.size) / 2.0}.floor();

        bool       hover = VECINRECT(COORDS, currentPos.x, currentPos.y, currentPos.x + b.size + BARBUTTONPADDING, currentPos.y + b.size);

        if (hover)
            newState |= (1u << i);

        offset += BARBUTTONPADDING + b.size;
    }

    if (newState != m_iButtonHoverState) {
        // Button glyphs are cached per bar now, so redrawing a glyph here does
        // not affect buttons in other windows.
        m_iButtonHoverState = newState;
        damageEntire();
    }
}
