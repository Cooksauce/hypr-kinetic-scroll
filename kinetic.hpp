#pragma once
#include "fling.hpp"
#include <chrono>
#include <hyprland/src/devices/IPointer.hpp>
#include <wayland-server-core.h>
#include <cstdint>
#include <unordered_map>
#include <string>

class KineticState {
  public:
    KineticState();
    ~KineticState();

    void onAxis(IPointer::SAxisEvent& e);
    void onPointerFrame();
    void onTouchpadContact(uint32_t fingers = 0, uint32_t timeMs = 0);
    void stopKinetic(const char* reason = nullptr);
    void setAppRule(const std::string& appClass, bool enabled);
    void setDefaultAppRule(bool enabled);
    void resetAppRules();

  private:
    static int onStopTimer(void* data);
    static int onDecayTimer(void* data);
    void       beginDecay(const char* reason);
    void       emitSyntheticScroll(fling::Point delta);
    bool       hasAppRule(const std::string& windowClass) const;
    bool       shouldProcessForWindow(const std::string& windowClass) const;

    fling::History m_history;
    fling::Curve   m_curve;
    fling::Booster m_booster;
    fling::Point   m_frameDelta;
    double         m_launchFactor = 1;
    uint32_t       m_launchMods = 0;
    fling::Point   m_emitted;
    std::chrono::steady_clock::time_point m_start;
    uint32_t  m_lastEventMs           = 0;
    bool      m_tracking              = false;
    bool      m_decaying              = false;
    bool      m_fingerScroll          = false;
    bool      m_axisStopInFrame       = false;
    bool      m_cancelOnStopTimer     = false;
    uintptr_t m_scrollTargetWindowKey = 0;
    uintptr_t m_scrollTargetSurfaceKey = 0;

    wl_event_source* m_stopTimer  = nullptr;
    wl_event_source* m_decayTimer = nullptr;

    std::unordered_map<std::string, bool> m_perAppRules;
    bool                                  m_defaultAppRule = true;
};
