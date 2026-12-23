#pragma once

// Marks an entity as the audio listener (usually the main camera or player).
// Position/orientation is the entity's place in the world (its parents included).
// Only one listener is active at a time; the first one found in the registry wins.
// A level without one is heard from its main camera (AudioSystem::updateSpatial).
struct AudioListenerComponent {
    float masterVolume = 1.0f;
};
