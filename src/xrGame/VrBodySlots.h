#pragma once
#include "VrBodySlotPolicy.h"
#include "VrHandOccupancy.h"

class CActor;
class CInventoryItem;

// An animation-only item: binoculars-class but outside the binoculars slot,
// made active by a script to play first-person hand animations (e.g. a mod's
// "empty hands" between weapons, or an inspection). The tracked hands replace
// it: in VR it is no item in a hand. It neither blocks a holster draw nor
// poses the arm, and it is not taken for the binoculars. Left active, so a
// script waiting for it to be drawn still sees it.
bool VrHandsOnlyItem(CInventoryItem* item);
// The active item as a weapon in a hand: none for an animation-only item.
class CWeapon;
CWeapon* VrHeldWeapon(CActor& actor);

// Body slots (vr_body_slots): a squeeze at a place on the body takes the item
// kept there (see VrBodySlotPolicy.h for the layout). Knife, grenade, bolt and
// binoculars are drawn, or put away when already in use; the detector is
// switched on or off; the PDA on the centre belt opens the PDA and reaching over
// the off-hand shoulder opens the inventory. A chest pocket puts its quick-use item
// in the hand; held to the mouth (or with the trigger pulled) it is used.

// World position of a body slot.
bool VrBodySlotPoint(CActor& actor, int kind, Fvector& point);
// The nearest body slot this hand can use now, or -1.
int VrBodySlotCandidate(CActor& actor, int hand, const Fvector& position, float& distance);
// Takes, puts away, toggles or opens what the slot holds. True when it
// changed the active inventory slot.
bool VrBodySlotTake(CActor& actor, int kind, int hand);
// A light pulse when a hand enters a slot's reach.
void VrBodySlotHover(CActor& actor, const bool* tracked, const Fmatrix* hands);
// Holster point for a knife or binoculars held as a physical weapon.
bool VrBodySlotHolster(CActor& actor, u16 inventory_slot, Fvector& point, float& range);
// The hand holding the switched-on detector, or -1.
int VrDetectorHand(CActor& actor);
// Where the detector or flashlight is drawn in that hand (its first-person
// model's transform).
bool VrDevicePose(CActor& actor, Fmatrix& pose);
// Where the knife or binoculars (the first-person model) is held in its hand.
bool VrKnifePose(CActor& actor, Fmatrix& pose);
// The grenade (or other missile) in the hand that took it, as its first-
// person idle's hand holds it: its first-person model at that pose. False
// before it is drawn, once thrown, or without a sampled hold (the world
// model is then drawn at the hand, as before).
bool VrMissilePose(CActor& actor, Fmatrix& pose);
// The first-person idle animation's right hand around the knife or
// binoculars (hand bone in the world and every bone's local pose), for the
// arms to draw exactly.
bool VrItemBones(CActor& actor, int side, struct VrHandBones& bones);
// Draws the grenade in the hand, its pin out in the hand that pulled it
// (false: draw the game's own first-person model).
bool VrRenderGrenade(CActor& actor);
// Places the detector or flashlight and the knife in their hands as the game
// holds them in first person, and makes that the device's first-person
// transform. Right after the first-person HUD's own update, each frame.
void VrUpdateHudItems(CActor& actor);
// Draws its screen (artefact detectors' displays) on it: per eye, after
// vr_world_overlay.
void RenderVrDeviceUI(CActor& actor);
// Where an item without a VR weapon profile (knife, unsupported weapon,
// grenade, bolt) is drawn in a hand: its world model at the grip.
bool VrHeldItemPose(int hand, Fmatrix& pose);
// Binoculars held up to the eyes (their eyepieces at the eyes, looking where
// the head looks): the magnified view is asked for each update and drawn on
// two lenses just ahead of the eyes (per eye, after vr_world_overlay); the
// binoculars' own model is not drawn meanwhile.
bool VrBinocularsAtEyes(CActor& actor);
// A free hand at the side or top of the head (the helmet): its trigger
// switches the headlamp and its upper face button (B/Y) night vision, as
// the desktop keys do. Once per frame.
void VrHeadGestureUpdate(CActor& actor, const bool* tracked, const Fmatrix* hands);
void VrBinocularsUpdate(CActor& actor);
void RenderVrBinoculars(CActor& actor);
// Items held from the belt are let go with the grip: the knife and
// binoculars go back on the belt and the detector or flashlight is put away.
// A swing of the knife hits what its blade passes; the flashlight's trigger
// switches its light. Once per frame after the body-slot grabs.
void VrHandItemsUpdate(CActor& actor, const bool* tracked, const bool* grip);
// The hand holding the active grenade or bolt, or -1.
int VrMissileHand(CActor& actor);
// Grenades and bolts thrown by hand: closing the hand readies one; letting
// go while the hand moves faster than 1.5 m/s throws it with the hand's
// velocity (times vr_throw_scale); opening it gently keeps a grenade
// unreadied and puts a bolt back in its pouch. After a throw the next bolt
// waits in the pouch for the hand to take it. Once per frame after the
// body-slot grabs.
void VrMissileUpdate(CActor& actor, const bool* tracked, const Fmatrix* hands, const bool* grip);
// A bolt picked up off the ground, let go by this hand: thrown as one from
// the pouch is (its peak velocity times vr_throw_scale, plus the body's).
// False when let go gently: it falls.
class CMissile;
bool VrLooseBoltThrow(CActor& actor, int hand, CMissile& bolt, Fvector& velocity);
// Items held from chest pockets: used at the mouth or by the trigger, put
// back when the grip opens. Once per frame after the body-slot grabs.
void VrPocketUpdate(CActor& actor, const bool* tracked, const Fmatrix* hands, const bool* grip);

// The one owner of what each hand holds (VrHandOccupancy.h, CONTEXT.md).
vr::HandOccupancy& VrHands(CActor& actor);
// The hand holding `kind` (the right first), or -1.
int VrHandOf(CActor& actor, vr::Holding kind);
// A hand takes something; false (logged under vr_contact_debug) when the
// owner refuses because that hand holds or works something else.
bool VrHandsClaim(CActor& actor, int hand, vr::Holding kind, u16 id=u16(-1), int detail=-1);
// The hand lets go of `kind` (nothing when it holds something else).
void VrHandsLetGo(CActor& actor, int hand, vr::Holding kind);
// Lets go of `kind` in whichever hand holds it.
void VrHandsLetGoOf(CActor& actor, vr::Holding kind);
// The hand carries something (not the weapon or a rung): a world item, a
// pocket item, a bolt, a grenade, a device or a belt item. It takes nothing
// else meanwhile, and shows no rings, except at the place that item goes
// back to.
bool VrHandsHoldItem(CActor& actor, int hand);
// Once a frame at the start of the VR update: lets go of holdings whose item
// is gone, places a device opened by a key, and holds again a weapon drawn
// without its holding.
void VrHandsUpdate(CActor& actor);
// Once a frame at the end of the VR update: lets go of what left a hand
// during it.
void VrHandsFinish(CActor& actor);
// After the weapons' interactions: whether the support hand works the held
// weapon (VR mode only, spec decision 4).
void VrHandsNoteSupport(CActor& actor);
// Clears `place`'s side for an item drawn without a hand (spec decision 6):
// puts its holding back where it has a place, else lets it fall.
void VrHandsClearForDraw(CActor& actor, const vr::HandOccupancy::Placement& place);
// With the body shown: a place (x right, height above the pelvis, z
// forward, in its frame) moved out of the body to just beyond its surface.
Fvector VrOnBodySurface(CActor& actor, float x, float height, float z);
// With the body shown: the world point of an on-body place
// (vr::BodySlotOnBody) from the body's pelvis frame, just outside the body.
Fvector VrOnBodyPlace(CActor& actor, const Fmatrix& pelvis, float angle, float height);
// With the body shown, how far vr_hip_height moves the belt (slots, pouch,
// hip holsters) from the body's hips: its difference from the default
// 0.65 m, a larger drop below the eyes lower.
float VrBodyHipShift();
// The hand is at the equipment (a body slot, holster or ammunition pouch),
// where a squeeze takes from it rather than grabbing what the hand points at.
// hand: only body slots that would act on that hand's squeeze count (-1: any).
bool VrHandAtEquipment(CActor& actor, const Fvector& position, int hand=-1);
// A hand at the side or top of the head (the helmet gestures).
bool VrHandAtHead(const Fvector& position);
bool VrDebugGesture();
// The free hand is at the helmet (VrHeadGestureUpdate): its face buttons
// are the helmet's (headlamp, night vision, quick save), not their usual
// actions.
bool VrHeadGesture(int hand);
// The hand holds a device, a belt item, a grenade or bolt, a pocket item or
// a world item: it has no pointer ray.
bool VrHandHolding(CActor& actor, int hand);
// While the PDA window is open, a squeeze at its place on the belt closes it.
void VrPdaUpdate(CActor& actor);
// Frees the bolt pouch model.
void ReleaseVrBodySlots(CActor& actor);
// Draws the items carried in body slots on the belt (bolts as a pouch), the PDA on the centre belt,
// the detector in the off hand, the pocket item a hand is reaching for and
// the one it holds (world scene graph).
void RenderVrBodySlots(CActor& actor);
