#pragma once
// A VR hand's side and role (CONTEXT.md: Side, Role). Header-only, without
// engine types, so tests/vr can use it. xrEngine's vr:: functions take the
// side as 0 (left) or 1 (right): Index converts.
namespace vr
{
// The physical hand: fixed for a controller.
enum class Side : int { Left=0, Right=1 };
// What a hand does for the held weapon; relative to it, so the same side can
// change role (a hand over).
enum class Role : int { Support=0, Weapon=1 };

constexpr int Index(Side side) { return side==Side::Right ? 1 : 0; }
constexpr int Index(Role role) { return role==Role::Weapon ? 1 : 0; }
constexpr Side SideFromIndex(int index) { return index ? Side::Right : Side::Left; }
constexpr Role RoleFromIndex(int index) { return index ? Role::Weapon : Role::Support; }
constexpr Side Other(Side side) { return side==Side::Right ? Side::Left : Side::Right; }
// The side doing `role` when the weapon hand is `weapon`.
constexpr Side SideOf(Role role, Side weapon) { return role==Role::Weapon ? weapon : Other(weapon); }
}
