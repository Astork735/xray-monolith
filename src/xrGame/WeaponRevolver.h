#pragma once
#include "weaponcustompistol.h"

class CWeaponRevolver :
	public CWeaponCustomPistol
{
	typedef CWeaponCustomPistol inherited;
public:
	CWeaponRevolver();
    // VR loads its cylinder by hand where the reload shows it open (MeasureRevolver);
    // the profile otherwise leaves it to the game's own reload.
    bool VrPhysicalMechanismAvailable() const override { return true; }
	virtual ~CWeaponRevolver();

	virtual void Load(LPCSTR section);
	virtual void PlayAnimReload();

protected:
	virtual bool AllowFireWhileWorking() { return true; }
	ESoundTypes m_eSoundClose;
};
