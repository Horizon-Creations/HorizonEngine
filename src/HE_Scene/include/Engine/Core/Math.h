#pragma once
// Engine::Core::Math (Core.md): pure and deterministic. Trigonometry takes
// radians, engine rotations are degrees: convert with radians()/degrees().
#include <Engine/EngineTypes.h>

namespace Engine::Core::Math {

float sin(float x);
float cos(float x);
float tan(float x);
float atan2(float y, float x);
float sqrt(float x);
float abs(float x);
float floor(float x);
float ceil(float x);
float round(float x);                  // halves away from zero
float sign(float x);                   // -1 / 0 / 1
float radians(float degrees);
float degrees(float radians);
float pow(float base, float exp);
float mod(float a, float b);           // sign of a; b == 0 logs an error, 0
float min(float a, float b);
float max(float a, float b);
float clamp(float x, float lo, float hi);
float lerp(float a, float b, float t); // t unclamped

// Bitwise on the 32-bit int, two's complement. A count of 32 or more shifts
// everything out; a negative count shifts the other way.
int bitAnd(int a, int b);
int bitOr(int a, int b);
int bitXor(int a, int b);
int bitNot(int x);
int shiftLeft(int x, int count);
int shiftRight(int x, int count);      // arithmetic

float length(Vec2 v);
float length(Vec3 v);
float distance(Vec2 a, Vec2 b);
float distance(Vec3 a, Vec3 b);
// A row names one function, so HorizonCode and the scripts call the Vec3
// overloads by these names.
float length3(Vec3 v);
float distance3(Vec3 a, Vec3 b);
Vec3  normalize(Vec3 v);               // the zero vector stays zero
float dot(Vec3 a, Vec3 b);
Vec3  cross(Vec3 a, Vec3 b);

} // namespace Engine::Core::Math
