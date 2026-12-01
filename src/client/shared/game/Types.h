#pragma once
// Basic engine math types (layout-compatible with GTA SA Definitive Edition x64).
#include <cmath>
#include <cstdint>

namespace game {

struct CVector {
    float x = 0, y = 0, z = 0;
    CVector() = default;
    constexpr CVector(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    CVector operator+(const CVector& o) const { return {x + o.x, y + o.y, z + o.z}; }
    CVector operator-(const CVector& o) const { return {x - o.x, y - o.y, z - o.z}; }
    CVector operator*(float s) const { return {x * s, y * s, z * s}; }
    CVector& operator+=(const CVector& o) {
        x += o.x;
        y += o.y;
        z += o.z;
        return *this;
    }
    float Length() const { return std::sqrt(x * x + y * y + z * z); }
    float Length2D() const { return std::sqrt(x * x + y * y); }
    float Dot(const CVector& o) const { return x * o.x + y * o.y + z * o.z; }
    CVector Cross(const CVector& o) const { return {y * o.z - z * o.y, z * o.x - x * o.z, x * o.y - y * o.x}; }
    CVector Normalized() const {
        float l = Length();
        return l > 1e-6f ? CVector{x / l, y / l, z / l} : CVector{0, 0, 1};
    }
};
static_assert(sizeof(CVector) == 12);

struct CVector2D {
    float x = 0, y = 0;
};

struct RwV3d {
    float x, y, z;
};

struct RwRGBA {
    uint8_t r, g, b, a;
};

struct CRGBA {
    uint8_t r = 255, g = 255, b = 255, a = 255;
};

// RwMatrix-compatible matrix plus the attachment fields. The rows are as in 1.0 (right, forward, up, pos with a 4-byte
// pad each).
// DE: CPhysical::CPhysical (0x14115B460) writes the identity into a pool matrix at +0x00 right, +0x10 forward (y=1 at
// +0x14), +0x28 up.z = 1, +0x30 pos; SET_CHAR_HEADING (0x1410D4BF0) writes the rotation into +0x00/+0x04/+0x10/+0x14.
// The matrix pool allocator (0x14116B860) stores the owner at +0x50 and links the pool list at +0x58/+0x60, so the
// CMatrix proper is 0x50 bytes: RwMatrix 0x40, then the attach pointer (8 B after the x64 widening) and its owns flag.
struct CMatrix {
    CVector right;
    uint32_t flags;
    CVector forward;  // "up" in RW terms; SA calls it forward (Y axis)
    uint32_t pad1;
    CVector up;       // "at" in RW terms; Z axis
    uint32_t pad2;
    CVector pos;
    uint32_t pad3;
    void* attachMatrix;  // +0x40 [INFERENCE: x64 widening of the 1.0 field, total size fixed by the 0x50 owner offset]
    bool ownsAttachedMatrix;
    uint8_t pad4[7];
};
static_assert(sizeof(CMatrix) == 0x50);

struct CQuaternion {
    float x = 0, y = 0, z = 0, w = 1;
};

// Simple transform used by CPlaceable when no matrix is allocated.
// DE: entity+0x08 pos, +0x14 heading (SET_CHAR_HEADING writes ped+0x14 when the matrix is null).
struct CSimpleTransform {
    CVector pos;
    float heading;
};

inline float WrapAngle(float a) {
    while (a > 3.14159265f) a -= 6.2831853f;
    while (a < -3.14159265f) a += 6.2831853f;
    return a;
}

inline float LerpAngle(float a, float b, float t) { return WrapAngle(a + WrapAngle(b - a) * t); }

}  // namespace game
