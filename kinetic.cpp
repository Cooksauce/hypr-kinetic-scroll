#include "kinetic.hpp"
#include "globals.hpp"
#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/config/ConfigValue.hpp>
#include <chrono>
#include <cmath>
#include <string>
#include <fstream>
#include <cstdint>
#include <cctype>
#include <sstream>

static bool classLooksLikeBrowser(std::string cls) {
    for (auto& c : cls)
        c = std::tolower(static_cast<unsigned char>(c));

    return cls.find("firefox") != std::string::npos || cls.find("chrom") != std::string::npos || cls.find("brave") != std::string::npos ||
           cls.find("vivaldi") != std::string::npos || cls.find("opera") != std::string::npos || cls.find("librewolf") != std::string::npos ||
           cls.find("zen") != std::string::npos;
}

static bool classInList(std::string cls, std::string list) {
    for (auto& c : cls)
        c = std::tolower(static_cast<unsigned char>(c));

    for (auto& c : list) {
        if (c == ',')
            c = ' ';
        else
            c = std::tolower(static_cast<unsigned char>(c));
    }

    std::istringstream iss(list);
    for (std::string item; iss >> item;) {
        if (item == cls)
            return true;
    }

    return false;
}

struct SScrollTargetKeys {
    uintptr_t windowKey  = 0;
    uintptr_t surfaceKey = 0;
};

bool KineticState::hasAppRule(const std::string& windowClass) const {
    return m_perAppRules.contains(windowClass);
}

bool KineticState::shouldProcessForWindow(const std::string& windowClass) const {
    const auto it = m_perAppRules.find(windowClass);
    if (it != m_perAppRules.end())
        return it->second;
    return m_defaultAppRule;
}

void KineticState::setAppRule(const std::string& appClass, bool enabled) {
    m_perAppRules[appClass] = enabled;
}

void KineticState::setDefaultAppRule(bool enabled) {
    m_defaultAppRule = enabled;
}

void KineticState::resetAppRules() {
    m_perAppRules.clear();
    m_defaultAppRule = true;
}

static SScrollTargetKeys currentScrollTargetKeys() {
    SScrollTargetKeys out;

    if (g_pInputManager) {
        const auto PWIN = g_pInputManager->m_lastMouseFocus.lock();
        out.windowKey   = PWIN ? reinterpret_cast<uintptr_t>(PWIN.get()) : 0;
    }

    if (g_pSeatManager) {
        const auto PSURF = g_pSeatManager->m_state.pointerFocus.lock();
        out.surfaceKey   = PSURF ? reinterpret_cast<uintptr_t>(PSURF.get()) : 0;
    }

    return out;
}

KineticState::KineticState() {
    auto* loop = g_pCompositor->m_wlEventLoop;
    m_stopTimer  = wl_event_loop_add_timer(loop, onStopTimer, this);
    m_decayTimer = wl_event_loop_add_timer(loop, onDecayTimer, this);
}

KineticState::~KineticState() {
    if (m_stopTimer)
        wl_event_source_remove(m_stopTimer);
    if (m_decayTimer)
        wl_event_source_remove(m_decayTimer);
}

void KineticState::onAxis(IPointer::SAxisEvent& e) {
    static uint64_t s_lastNotifyMs = 0;

    if (!getKineticConfigInt("enabled", 1))
        return;

    const auto targetKeys = currentScrollTargetKeys();

    if (getKineticConfigInt("stop_on_target_change", 1) && m_scrollTargetWindowKey != 0) {
        const bool windowChanged = targetKeys.windowKey != 0 && targetKeys.windowKey != m_scrollTargetWindowKey;
        const bool surfaceChanged = targetKeys.surfaceKey != 0 && targetKeys.surfaceKey != m_scrollTargetSurfaceKey;
        if (windowChanged || surfaceChanged)
            stopKinetic("targetChanged");
    }

    const auto PWIN = g_pInputManager ? g_pInputManager->m_lastMouseFocus.lock() : nullptr;
    if (PWIN) {
        const bool hasRule = hasAppRule(PWIN->m_class);
        if (classInList(PWIN->m_class, getKineticConfigString("disabled_classes", ""))) {
            if (m_decaying)
                stopKinetic("disabledClasses");
            return;
        }

        if (!shouldProcessForWindow(PWIN->m_class)) {
            if (m_decaying)
                stopKinetic("appRule");
            return;
        }

        if (getKineticConfigInt("disable_in_browser", 1) && !hasRule && classLooksLikeBrowser(PWIN->m_class)) {
            if (m_decaying)
                stopKinetic("browserFocus");
            return;
        }
    }

    // Only handle touchpad scrolling (some devices report as mouse with smooth deltas)
    const bool touchpadSource = (e.source == WL_POINTER_AXIS_SOURCE_FINGER || e.source == WL_POINTER_AXIS_SOURCE_CONTINUOUS);
    const bool smoothMouse    = (e.mouse && e.deltaDiscrete == 0);
    if (!touchpadSource && !smoothMouse)
        return;

    if (e.delta == 0.0 && e.deltaDiscrete == 0) {
        if (touchpadSource && m_tracking) {
            m_axisStopInFrame = true;
            m_lastEventMs = e.timeMs;
        }
        return;
    }

    // A fresh scroll can arrive without a preceding hold event.
    const bool finger = e.source == WL_POINTER_AXIS_SOURCE_FINGER;
    if (m_decaying)
        onTouchpadContact(finger ? 2 : 0, e.timeMs);
    if (!finger || !targetKeys.windowKey || targetKeys.windowKey != m_scrollTargetWindowKey || targetKeys.surfaceKey != m_scrollTargetSurfaceKey)
        m_booster = {};

    m_tracking              = true;
    m_fingerScroll          = finger;
    m_scrollTargetWindowKey = targetKeys.windowKey;
    m_scrollTargetSurfaceKey = targetKeys.surfaceKey;

    const bool vertical = e.axis == WL_POINTER_AXIS_VERTICAL_SCROLL;
    const fling::Point delta = vertical ? fling::Point{0, e.delta} : fling::Point{e.delta, 0};
    m_history.add(e.timeMs, delta);
    if (touchpadSource)
        m_frameDelta = m_frameDelta + delta;
    const uint32_t dt = e.timeMs - m_lastEventMs;
    m_lastEventMs = e.timeMs;

    if (getKineticConfigInt("debug", 0)) {
        auto     now    = std::chrono::steady_clock::now();
        uint64_t nowMs  = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        if (nowMs - s_lastNotifyMs > 200) {
            const char* axis = e.axis == WL_POINTER_AXIS_VERTICAL_SCROLL ? "v" : "h";
            std::string msg = "[hypr-kinetic-scroll] axis=" + std::string(axis) +
                              " delta=" + std::to_string(e.delta) +
                              " source=" + std::to_string((int)e.source) +
                              " mouse=" + std::to_string(e.mouse ? 1 : 0) +
                              " discrete=" + std::to_string(e.deltaDiscrete) +
                              " dt=" + std::to_string(dt) +
                              " self=" + std::to_string(reinterpret_cast<uintptr_t>(this));
            HyprlandAPI::addNotification(PHANDLE, msg, CHyprColor{0.2, 0.6, 1.0, 1.0}, 1000);
            std::ofstream log("/tmp/hypr-kinetic-scroll.log", std::ios::app);
            if (log.is_open())
                log << msg << "\n";
            s_lastNotifyMs = nowMs;
        }
    }

    // Never fling on inactivity alone for a touchpad. Smooth mice without
    // an explicit axis stop still use the original timeout fallback.
    m_cancelOnStopTimer = touchpadSource;
    wl_event_source_timer_update(m_stopTimer, touchpadSource ? fling::History::idleMs : 50);
    // Ensure decay timer is off while actively tracking
    wl_event_source_timer_update(m_decayTimer, 0);
}

void KineticState::onPointerFrame() {
    // One axis can stop while the other is still moving in this frame.
    if (m_tracking && m_frameDelta.speed() > 0)
        m_booster.update(m_lastEventMs, m_frameDelta * m_launchFactor);
    else if (m_tracking && m_axisStopInFrame)
        beginDecay("axisStop");
    m_axisStopInFrame = false;
    m_frameDelta = {};
}

void KineticState::onTouchpadContact(uint32_t fingers, uint32_t timeMs) {
    if (m_decaying && m_fingerScroll && fingers == 2) {
        // Stop emitting immediately. Only an active follow-up swipe may
        // reuse the old launch velocity, never an idle lift.
        const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - m_start;
        m_booster = fling::Booster(m_curve, elapsed.count(), timeMs);
        m_decaying = false;
        m_tracking = true;
        m_history = {};
        m_cancelOnStopTimer = true;
        wl_event_source_timer_update(m_decayTimer, 0);
        wl_event_source_timer_update(m_stopTimer, fling::Booster::timeoutMs);
    } else if (m_tracking || m_decaying) {
        stopKinetic("touchpadContact");
    }
}

void KineticState::stopKinetic(const char* reason) {
    if (getKineticConfigInt("debug", 0)) {
        std::ofstream log("/tmp/hypr-kinetic-scroll.log", std::ios::app);
        if (log.is_open())
            log << "[hypr-kinetic-scroll] stopKinetic reason=" << (reason ? reason : "(null)") << " self=" << this << "\n";
    }
    m_history              = {};
    m_booster              = {};
    m_frameDelta           = {};
    m_axisStopInFrame      = false;
    m_tracking             = false;
    m_decaying             = false;
    m_fingerScroll         = false;
    m_cancelOnStopTimer    = false;
    m_lastEventMs          = 0;
    m_scrollTargetWindowKey = 0;
    m_scrollTargetSurfaceKey = 0;
    wl_event_source_timer_update(m_stopTimer, 0);
    wl_event_source_timer_update(m_decayTimer, 0);
}

int KineticState::onStopTimer(void* data) {
    auto* self = static_cast<KineticState*>(data);

    if (!self->m_tracking)
        return 0;

    if (self->m_cancelOnStopTimer) {
        self->stopKinetic("gestureIdle");
        return 0;
    }

    self->beginDecay("fallbackTimeout");
    return 0;
}

void KineticState::beginDecay(const char* reason) {
    if (!m_tracking)
        return;

    if (getKineticConfigInt("debug", 0)) {
        std::ofstream log("/tmp/hypr-kinetic-scroll.log", std::ios::app);
        if (log.is_open())
            log << "[hypr-kinetic-scroll] beginDecay reason=" << reason << " self=" << this << "\n";
    }

    const auto velocity = m_history.velocity(m_lastEventMs) * getKineticConfigFloat("delta_multiplier", 1.0);
    // Keep the existing cutoff in raw units per nominal 8 ms, independent
    // of the timer interval. It only gates launch, never the curve's tail.
    if (velocity.speed() * 0.008 < getKineticConfigFloat("min_velocity", 0.25)) {
        stopKinetic("belowThreshold");
        return;
    }

    static auto globalFactor = CConfigValue<Config::FLOAT>("input:touchpad:scroll_factor");
    const auto window = g_pInputManager->m_lastMouseFocus.lock();
    const double factor = window ? window->getScrollTouchpad() : *globalFactor;
    const Vector2D size = window ? window->m_realSize->value() : Vector2D{1920, 1080};
    const auto mods = g_pInputManager->getModsFromAllKBs();
    const auto release = velocity * factor;
    const auto carry = mods == m_launchMods ? m_booster.carry(m_lastEventMs, release) : fling::Point{};
    m_curve = fling::Curve(release, {size.x, size.y}, carry);
    m_booster = {};
    m_launchMods = mods;
    m_launchFactor = factor;
    if (m_curve.duration == 0) {
        stopKinetic("noTravel");
        return;
    }
    const int interval = std::max(1, getKineticConfigInt("interval_ms", 8));
    const int elapsed = m_history.elapsedAtLift(m_lastEventMs, interval);
    m_start = std::chrono::steady_clock::now() - std::chrono::milliseconds(elapsed);
    m_emitted = {};

    m_tracking = false;
    m_decaying = true;
    m_cancelOnStopTimer = false;

    wl_event_source_timer_update(m_stopTimer, 0);
    wl_event_source_timer_update(m_decayTimer, interval - elapsed);
}

int KineticState::onDecayTimer(void* data) {
    auto* self = static_cast<KineticState*>(data);

    if (!self->m_decaying) {
        if (getKineticConfigInt("debug", 0)) {
            std::ofstream log("/tmp/hypr-kinetic-scroll.log", std::ios::app);
            if (log.is_open())
                log << "[hypr-kinetic-scroll] decayTimer skipped (not decaying)\n";
        }
        return 0;
    }

    const auto targetKeys = currentScrollTargetKeys();

    if (getKineticConfigInt("stop_on_target_change", 1) && self->m_scrollTargetWindowKey != 0) {
        const bool windowChanged  = targetKeys.windowKey != 0 && targetKeys.windowKey != self->m_scrollTargetWindowKey;
        const bool surfaceChanged = targetKeys.surfaceKey != 0 && targetKeys.surfaceKey != self->m_scrollTargetSurfaceKey;
        if (windowChanged || surfaceChanged) {
            self->stopKinetic("targetChangedDecay");
            return 0;
        }
    }

    const auto PWIN = g_pInputManager ? g_pInputManager->m_lastMouseFocus.lock() : nullptr;
    if (PWIN) {
        const bool hasRule = self->hasAppRule(PWIN->m_class);
        if (classInList(PWIN->m_class, getKineticConfigString("disabled_classes", ""))) {
            self->stopKinetic("disabledClassesDecay");
            return 0;
        }

        if (!self->shouldProcessForWindow(PWIN->m_class)) {
            self->stopKinetic("appRuleDecay");
            return 0;
        }

        if (getKineticConfigInt("disable_in_browser", 1) && !hasRule && classLooksLikeBrowser(PWIN->m_class)) {
            self->stopKinetic("browserDecay");
            return 0;
        }
    }

    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - self->m_start;
    const auto position = self->m_curve.position(elapsed.count());
    // Quantize cumulative position, so subpixel remainders survive each tick.
    const fling::Point rounded{std::round(position.x * 256) / 256, std::round(position.y * 256) / 256};
    self->emitSyntheticScroll(rounded - self->m_emitted);
    self->m_emitted = rounded;
    if (elapsed.count() >= self->m_curve.duration) {
        self->stopKinetic("decayDone");
        return 0;
    }

    wl_event_source_timer_update(self->m_decayTimer, std::max(1, getKineticConfigInt("interval_ms", 8)));
    return 0;
}

void KineticState::emitSyntheticScroll(fling::Point delta) {
    if (delta.x == 0 && delta.y == 0)
        return;
    auto     now         = std::chrono::steady_clock::now();
    uint32_t timeMs      = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();

    if (delta.y != 0) {
        g_pSeatManager->sendPointerAxis(
            timeMs,
            WL_POINTER_AXIS_VERTICAL_SCROLL,
            delta.y,
            0,   // discrete
            0,   // v120
            WL_POINTER_AXIS_SOURCE_CONTINUOUS,
            WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
    }

    if (delta.x != 0) {
        g_pSeatManager->sendPointerAxis(
            timeMs,
            WL_POINTER_AXIS_HORIZONTAL_SCROLL,
            delta.x,
            0,
            0,
            WL_POINTER_AXIS_SOURCE_CONTINUOUS,
            WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
    }

    g_pSeatManager->sendPointerFrame();
}
