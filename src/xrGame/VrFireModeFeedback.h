#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace vr
{
// Presentation only: selected mode and its brief label never enter a save.
struct FireModeFeedback
{
    char text[48]{};
    uint32_t started=0;
    bool active=false;
    // A scope's power (ShowPower): shown also while the support hand alone
    // carries the weapon, the hand that turns the ring.
    bool power=false;
    void Clear() { active=power=false; }
    void Show(int mode, uint32_t now)
    {
        if (mode==-1) std::strcpy(text,"Auto");
        else if (mode==1) std::strcpy(text,"Single");
        else if (mode>1) std::snprintf(text,sizeof(text),"%d-round burst",mode);
        else { Clear(); return; }
        started=now; active=true; power=false;
    }
    void ShowPump(bool pump, uint32_t now)
    {
        std::strcpy(text,pump ? "Pump action" : "Semi-auto");
        started=now; active=true; power=false;
    }
    // A variable scope's power while its ring turns ("4.5x").
    void ShowPower(float power, uint32_t now)
    {
        std::snprintf(text,sizeof(text),"%.1fx",power);
        started=now; active=true; this->power=true;
    }
    bool Visible(uint32_t now) const { return active && uint32_t(now-started)<=1500; }
};
}
