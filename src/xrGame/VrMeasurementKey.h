#pragma once
// The identity of a weapon's VR measurements: everything measuring reads
// from the weapon, its section (class, ltx, HUD section and animations), the
// HUD model and the magazine size, which an upgrade or a variant can change.
// Every cache of what is measured from it (the measurements, the contact
// geometry built from them) is keyed by it, so two variants sharing a model
// never share one built for the other. Engine-free, unit tested.
#include <cstdio>

template <typename String>
String VrMeasurementKey(const char* section, const char* visual, int magazine_size)
{
	char size[16];
	std::snprintf(size, sizeof(size), "%d", magazine_size);
	String key = section ? section : "";
	key.append("|").append(visual ? visual : "").append("|").append(size);
	return key;
}
