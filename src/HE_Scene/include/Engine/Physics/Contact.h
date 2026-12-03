#pragma once
// Engine::Physics::Contact: where and how two bodies met (Physics.md). The payload
// of onCollisionEnter; in HorizonCode the struct Physics.Contact.
#include <Engine/EngineTypes.h>

namespace Engine::Physics {

struct Contact
{
    Vec3 point            = Vec3(0.0f);   // world space
    Vec3 normal           = Vec3(0.0f);   // from the receiver towards the other body
    Vec3 relativeVelocity = Vec3(0.0f);   // the other body's velocity relative to the receiver
    float impulse         = 0.0f;         // N·s of the hit along the normal, summed over the contact points
};

} // namespace Engine::Physics
