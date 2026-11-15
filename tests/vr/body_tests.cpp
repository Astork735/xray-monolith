#include "../../src/xrEngine/Vr/vr_crouch_policy.h"
#include "../../src/xrGame/VrBodySlotPolicy.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "check.h"

int main()
{
    // Inventory Wield / key / loaded-save knives remain out with an open
    // hand, then stow on the first squeeze-release, in either holding hand.
    constexpr uint16_t none=uint16_t(-1), knife=12, binoculars=23, gun=34;
    for (int holding=0; holding<2; ++holding)
    {
        bool tracked[2]={true,true}, grip[2]={false,false};
        int hand=-1; uint16_t item=none;
        const auto step=[&](uint16_t active,uint16_t queued,uint16_t candidate)
        { return vr::UpdateBeltGrip(hand,item,active,queued,candidate,holding,tracked,grip); };
        CHECK(!step(knife,knife,knife) && hand==-1);
        grip[1-holding]=true; // the other hand cannot claim the knife
        CHECK(!step(knife,knife,knife) && hand==-1);
        grip[holding]=true;
        CHECK(!step(knife,knife,knife) && hand==holding && item==knife);
        CHECK(!step(knife,knife,knife));
        tracked[holding]=false; grip[holding]=false;
        CHECK(!step(knife,knife,knife) && hand==holding); // tracking loss is not release
        tracked[holding]=true;
        CHECK(step(knife,knife,knife)); // tracking resumes with the hand open
        hand=-1; // caller requests native stow and clears the hold
        grip[holding]=true;
        CHECK(!step(knife,none,knife) && hand==-1); // hide already queued
        CHECK(!step(knife,gun,knife) && hand==-1);  // switch already queued
        CHECK(!step(gun,gun,none) && hand==-1);
        // A later draw works again; replacement clears the previous claim.
        CHECK(!step(knife,knife,knife) && hand==holding);
        CHECK(!step(gun,gun,none) && hand==-1);
        // Body-slot draws keep their claim during deferred activation.
        for (uint16_t belt : {knife,binoculars})
        {
            hand=holding; item=belt; grip[holding]=true;
            CHECK(!step(gun,belt,none) && hand==holding);
            CHECK(!step(belt,belt,none) && hand==holding);
            grip[holding]=false;
            CHECK(step(belt,belt,none));
            hand=holding; item=belt;
            CHECK(step(gun,belt,none)); // released before activation landed
            CHECK(!step(gun,gun,none) && hand==-1);
        }
        // Binoculars drawn without a hand still return to the chest.
        grip[holding]=true;
        CHECK(!step(binoculars,binoculars,none) && hand==-1);
        // Wield with the holding grip already closed: claim the resolved
        // hand at once, even with a stale prior item's ID.
        // The caller resolves handedness / an occupied dominant hand first.
        item=binoculars; hand=-1;
        tracked[holding]=false;
        CHECK(!step(knife,knife,knife) && hand==-1);
        tracked[holding]=true;
        CHECK(!step(knife,knife,knife) && hand==holding && item==knife);
        grip[holding]=false;
        CHECK(step(knife,knife,knife));
    }
    // Even ticks used to encode a future timestamp (now | 1), underflowing
    // the elapsed time and consuming on the first mouth-zone entry.
    for (unsigned start : {0u, 1000u, 1001u, 0xffffff80u})
    {
        unsigned since=0;
        CHECK(!vr::MouthDwell(start,true,since));
        CHECK(!vr::MouthDwell(start+vr::mouth_dwell_ms-1,true,since));
        CHECK(vr::MouthDwell(start+vr::mouth_dwell_ms,true,since));
        CHECK(!vr::MouthDwell(start+1000,false,since) && since==0);
        CHECK(!vr::MouthDwell(start+1001,true,since));
    }
    // Authored origins, body yaw, nonuniform scale: the grab target must
    // equal the transformed mesh centre, not its pivot or bounding sphere.
    struct Pose { vr::V3 i,j,k,c; };
    for (float yaw : {0.f, 0.7f, -1.4f})
    {
        Pose pose{{std::cos(yaw)*0.5f,0,-std::sin(yaw)*0.5f},
            {0,0.7f,0},{std::sin(yaw)*0.3f,0,std::cos(yaw)*0.3f},{0,0,0}};
        const vr::V3 authored{0.35f,-0.22f,0.11f}, target{-0.25f,1.1f,2.3f};
        vr::CenterBodyModel(pose,authored,target);
        const vr::V3 shown=pose.c+pose.i*authored.x+pose.j*authored.y+pose.k*authored.z;
        CHECK(vr::BodyDistance(shown,target)<1e-5f);
    }
    // Physical crouch thresholds (0.30 crouch, 0.60 low) with hysteresis.
    const float c=0.30f, l=0.60f;
    CHECK(vr::PhysicalStance(true,0.f,0,c,l)==0);
    CHECK(vr::PhysicalStance(true,0.1f,0,c,l)==0);            // standing taller
    CHECK(vr::PhysicalStance(true,-0.29f,0,c,l)==0);
    CHECK(vr::PhysicalStance(true,-0.30f,0,c,l)==1);
    CHECK(vr::PhysicalStance(true,-0.28f,1,c,l)==1);          // held inside hysteresis
    CHECK(vr::PhysicalStance(true,-0.25f,1,c,l)==0);          // released past it
    CHECK(vr::PhysicalStance(true,-0.59f,1,c,l)==1);
    CHECK(vr::PhysicalStance(true,-0.60f,1,c,l)==2);
    CHECK(vr::PhysicalStance(true,-0.57f,2,c,l)==2);
    CHECK(vr::PhysicalStance(true,-0.55f,2,c,l)==1);
    CHECK(vr::PhysicalStance(true,-0.10f,2,c,l)==0);          // straight up
    CHECK(vr::PhysicalStance(true,-0.70f,0,c,l)==2);          // straight down
    // Invalid tracking or a NaN sample keeps the previous stance.
    CHECK(vr::PhysicalStance(false,0.f,2,c,l)==2);
    CHECK(vr::PhysicalStance(true,NAN,1,c,l)==1);
    // A low depth configured above the crouch depth keeps the bands apart.
    CHECK(vr::PhysicalStance(true,-0.33f,0,0.30f,0.20f)==1);
    CHECK(vr::PhysicalStance(true,-0.40f,0,0.30f,0.20f)==2);
    // The deeper of stick and head wins.
    CHECK(vr::CombinedStance(0,1)==1 && vr::CombinedStance(2,1)==2 && vr::CombinedStance(0,0)==0);
    // A head flickering around one threshold changes stance at most once.
    int stance=0, changes=0;
    for (int i=0;i<200;++i)
    {
        const int next=vr::PhysicalStance(true,-0.30f+0.015f*std::sin(float(i)),stance,c,l);
        changes+=next!=stance; stance=next;
    }
    CHECK(changes<=1);

    // Body-slot frame: forward +Z puts "right" at +X; turned to face +X,
    // right is -Z (X-Ray is left-handed).
    const vr::V3 head{1.f,1.7f,2.f};
    vr::V3 p=vr::BodyToWorld(head,0.f,1.f,{0.2f,-0.5f,0.1f});
    CHECK(Near(p.x,1.2f) && Near(p.y,1.2f) && Near(p.z,2.1f));
    p=vr::BodyToWorld(head,1.f,0.f,{0.2f,-0.5f,0.1f});
    CHECK(Near(p.x,1.1f) && Near(p.y,1.2f) && Near(p.z,1.8f));
    p=vr::BodyToWorld(head,0.f,3.f,{0.2f,0.f,0.f});           // unnormalised forward
    CHECK(Near(p.x,1.2f) && Near(p.z,2.f));
    p=vr::BodyToWorld(head,0.f,0.f,{0.2f,0.f,0.f});           // degenerate forward
    CHECK(std::isfinite(p.x) && std::isfinite(p.z));
    // Both rendering modes share the new angle/height policy. Equipment
    // stays around the torso rather than being translated forward for visibility.
    vr::V3 places[vr::BodySlotCount+2];
    int place_count=0;
    for (int k=0;k<=vr::BodyPouch;++k)
    {
        vr::BodyPlace place, opposite;
        if (k==vr::BodyInventory) continue;
        CHECK(vr::BodySlotOnBody(k,false,place));
        CHECK(vr::BodySlotOnBody(k,true,opposite));
        const vr::V3 a=vr::BodySlotLocal(k,0.65f,0.22f,false);
        const vr::V3 b=vr::BodySlotLocal(k,0.65f,0.22f,true);
        CHECK(Near(a.y,place.height-0.65f));
        CHECK(Near(a.z,std::cos(place.angle)*(0.18f-vr::BodySlotInset(k))-0.20f));
        CHECK(Near(a.y,b.y) && Near(a.z,b.z));
        CHECK(vr::IsPocket(k) || k==vr::BodyPouch ? Near(a.x,b.x) : Near(a.x,-b.x));
        CHECK(Near(opposite.height,place.height));
        CHECK(a.z<=0.f); // a normal forward world reach remains clear
        CHECK(Near(vr::BodySlotLocal(k,0.85f).y,a.y-0.20f));
        places[place_count++]=a;
    }
    const auto inventory=vr::BodySlotLocal(vr::BodyInventory,0.65f);
    CHECK(Near(inventory.y,-0.10f) && inventory.z<0.f);
    CHECK(Near(inventory.y,vr::BodySlotLocal(vr::BodyInventory,0.90f).y));
    // Chest width is independent of hip width; belt and pockets follow hips.
    CHECK(Near(vr::BodySlotLocal(vr::BodyBinoculars,0.65f,0.30f).x,
        vr::BodySlotLocal(vr::BodyBinoculars,0.65f,0.22f).x));
    CHECK(std::fabs(vr::BodySlotLocal(vr::BodyKnife,0.65f,0.30f).x)>
        std::fabs(vr::BodySlotLocal(vr::BodyKnife,0.65f,0.22f).x));
    for (int k=vr::BodyPocket1;k<=vr::BodyPocket4;++k)
    {
        CHECK(vr::IsPocket(k));
        if (k>vr::BodyPocket1)
            CHECK(vr::BodySlotLocal(k,0.65f).x>vr::BodySlotLocal(k-1,0.65f).x);
    }
    CHECK(!vr::IsPocket(vr::BodyPda) && !vr::IsPocket(vr::BodySlotCount));
    CHECK(vr::BodySlotLocal(vr::BodyPocket2,0.65f).y>
        vr::BodySlotLocal(vr::BodyPocket1,0.65f).y);
    // Requested conventional belt stations: central PDA, ammo above the
    // physical left thigh. They stay put when the weapon hand changes.
    for (bool mirrored : {false,true})
    {
        vr::BodyPlace pda, ammo;
        CHECK(vr::BodySlotOnBody(vr::BodyPda,mirrored,pda));
        CHECK(vr::BodySlotOnBody(vr::BodyPouch,mirrored,ammo));
        CHECK(Near(pda.angle,0.f) && Near(pda.height,0.10f));
        CHECK(ammo.angle<0.f && Near(ammo.height,0.02f));
        const vr::V3 at=vr::BodySlotLocal(vr::BodyPda,0.65f,0.22f,mirrored);
        const vr::V3 left=vr::BodySlotLocal(vr::BodyPouch,0.65f,0.22f,mirrored);
        CHECK(Near(at.x,0.f) && left.x<at.x && left.y<at.y);
        CHECK(Near(at.y,-0.55f));
        CHECK(Near(at.z,0.18f-0.20f-0.03f)); // retain requested PDA inset
        CHECK(at.y<vr::BodySlotLocal(vr::BodyGrenade,0.65f,0.22f,mirrored).y);
    }
    // The mouth is below and in front of the eyes, turning with the head;
    // the chest pockets are well out of its reach.
    vr::V3 mouth=vr::MouthPoint(head,0.f,1.f);
    CHECK(Near(mouth.x,head.x) && Near(mouth.y,head.y-0.08f) && Near(mouth.z,head.z+0.08f));
    mouth=vr::MouthPoint(head,-1.f,0.f);
    CHECK(Near(mouth.x,head.x-0.08f) && Near(mouth.z,head.z));
    for (int k=vr::BodyPocket1;k<=vr::BodyPocket4;++k)
        CHECK(vr::BodyDistance(vr::MouthPoint(head,0.f,1.f),
            vr::BodyToWorld(head,0.f,1.f,vr::BodySlotLocal(k,0.72f)))>2.5f*vr::mouth_reach);

    // On-body layouts remain distinct across representative radii and
    // handedness settings. No point is shifted beyond the sampled contour.
    // The nearest-slot policy must select each occupied slot at its centre.
    for (float radius : {0.18f,0.22f,0.27f,0.32f})
        for (bool mirrored : {false,true})
        {
            vr::V3 points[vr::BodySlotCount];
            bool available[vr::BodySlotCount]{};
            for (int k=0;k<vr::BodySlotCount;++k)
            {
                vr::BodyPlace place;
                if (!vr::BodySlotOnBody(k,mirrored,place)) continue;
                available[k]=true;
                points[k]={std::sin(place.angle)*radius,place.height,std::cos(place.angle)*radius};
                CHECK(std::fabs(place.angle)<=3.14159265f/2.f+1e-4f);
                CHECK(Near(std::sqrt(points[k].x*points[k].x+points[k].z*points[k].z),radius));
            }
            for (int a=0;a<vr::BodySlotCount;++a)
            {
                if (!available[a]) continue;
                float distance=0.f;
                CHECK(vr::NearestBodySlot(points,available,vr::BodySlotCount,points[a],0.10f,distance)==a);
                for (int b=a+1;b<vr::BodySlotCount;++b)
                    if (available[b]) CHECK(vr::BodyDistance(points[a],points[b])>0.10f);
            }
            vr::BodyPlace pouch;
            CHECK(vr::BodySlotOnBody(vr::BodyPouch,mirrored,pouch));
            CHECK(Near(pouch.angle,-55.f*3.14159265f/180.f) && Near(pouch.height,0.02f));
            CHECK(!vr::BodySlotOnBody(vr::BodyInventory,mirrored,pouch));
        }

    // Belt station separation with the PDA inset included. This checks
    // position/reach geometry only: earlier silhouette estimates did not
    // establish comfort or visibility in the user's headset.
    for (float radius : {0.18f,0.22f,0.27f,0.32f})
        for (bool mirrored : {false,true})
        {
            vr::BodyPlace pda, pouch;
            CHECK(vr::BodySlotOnBody(vr::BodyPda,mirrored,pda));
            CHECK(vr::BodySlotOnBody(vr::BodyPouch,mirrored,pouch));
            const vr::V3 centre{0.f,pda.height,radius-vr::BodySlotInset(vr::BodyPda)};
            const vr::V3 left{std::sin(pouch.angle)*radius,pouch.height,std::cos(pouch.angle)*radius};
            CHECK(left.x<centre.x && left.y<centre.y);
            CHECK(vr::BodyDistance(centre,left)>0.16f);
        }

    // Nearest available slot within reach.
    vr::V3 points[vr::BodySlotCount];
    bool available[vr::BodySlotCount];
    for (int k=0;k<vr::BodySlotCount;++k)
    { points[k]=vr::BodyToWorld(head,0.f,1.f,vr::BodySlotLocal(k,0.72f)); available[k]=true; }
    float distance=0.f;
    vr::V3 hand=points[vr::BodyKnife]; hand.x+=0.03f;
    CHECK(vr::NearestBodySlot(points,available,vr::BodySlotCount,hand,0.10f,distance)==vr::BodyKnife);
    CHECK(Near(distance,0.03f));
    available[vr::BodyKnife]=false;                           // empty slot is skipped
    CHECK(vr::NearestBodySlot(points,available,vr::BodySlotCount,hand,0.10f,distance)!=vr::BodyKnife);
    hand={head.x+2.f,head.y,head.z};                          // out of reach
    CHECK(vr::NearestBodySlot(points,available,vr::BodySlotCount,hand,0.10f,distance)==-1);
    // Binoculars against a headset: eyepieces held to the shell sit 8-12 cm
    // ahead of the eyes, which the old 11 cm gate rarely let through.
    CHECK(vr::BinocularsAtEyesPolicy(0.12f,0.95f,false));
    CHECK(!vr::BinocularsAtEyesPolicy(0.12f,0.5f,false));         // looking elsewhere
    CHECK(!vr::BinocularsAtEyesPolicy(0.20f,0.95f,false));        // at the chest
    CHECK(vr::BinocularsAtEyesPolicy(0.20f,0.70f,true));          // kept while raised
    CHECK(!vr::BinocularsAtEyesPolicy(0.25f,0.95f,true));         // lowered
    // The eyepiece end faces the first-person camera, whichever way the
    // model was authored.
    CHECK(vr::BinocularEyepieceEnd(0.9f)==-1);                    // +Z looks away: eyepieces at -Z
    CHECK(vr::BinocularEyepieceEnd(-0.9f)==1);                    // +Z toward the camera
    CHECK(vr::BinocularEyepieceEnd(0.1f)==0);                     // across the view: nearer end
    CHECK(vr::BinocularEyepieceEnd(0.f)==0);                      // no first-person pose
    // Long guns: where put by hand while holstered wins (it is drawn from
    // there); otherwise the hand's shoulder, except slot 3's second long gun,
    // over the off-hand shoulder of the handedness setting.
    CHECK(vr::LongGunShoulderRight(0,false,false,true,true)==false);  // put on the left, right hand
    CHECK(vr::LongGunShoulderRight(1,true,true,false,true)==true);    // put on the right
    CHECK(vr::LongGunShoulderRight(-1,false,true,true,true)==true);   // drawn: follows the right hand
    CHECK(vr::LongGunShoulderRight(-1,false,false,false,true)==false);// drawn left-handed: left
    CHECK(vr::LongGunShoulderRight(-1,true,true,true,true)==false);   // slot 3 second: off-hand
    CHECK(vr::LongGunShoulderRight(-1,true,true,false,false)==true);  // left-handed player
    CHECK(vr::LongGunShoulderRight(-1,true,false,false,true)==false); // slot 3 alone: the hand
    std::printf("vr body tests passed\n");
    return 0;
}
