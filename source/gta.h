#pragma once

#include <cstddef>
#include <cstdint>
#include <xmmintrin.h>

namespace gta {

struct Vec2 {
    float x, y;
};

struct Vec3 {
    float x, y, z;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float scale) { return {a.x * scale, a.y * scale, a.z * scale}; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float Sqrt(float n) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(n))); }

struct Matrix {
    Vec3 right;
    std::uint32_t flags;
    Vec3 forward;
    std::uint32_t pad1;
    Vec3 up;
    std::uint32_t pad2;
    Vec3 position;
    std::uint32_t pad3;
};
static_assert(sizeof(Matrix) == 0x40);

struct RwMatrix {
    Vec3 right;
    std::uint32_t flags;
    Vec3 up;
    std::uint32_t pad1;
    Vec3 at;
    std::uint32_t pad2;
    Vec3 position;
    std::uint32_t pad3;
};
static_assert(sizeof(RwMatrix) == 0x40);

struct RwCamera;
struct RwFrame;
struct Entity;
struct Pad;

struct Mouse {
    std::uint8_t left, right, middle, wheelUp, wheelDown, extra1, extra2, pad;
    float wheel, x, y;
};
static_assert(sizeof(Mouse) == 0x14);

struct Collision {
    Vec3 point;
    float pad1;
    Vec3 normal;
    float pad2;
    std::uint8_t surfaces[8];
    float depth;
};
static_assert(sizeof(Collision) == 0x2C);

template<typename T>
T& Global(std::uintptr_t address) { return *reinterpret_cast<T*>(address); }

template<typename T>
T& Field(const void* object, std::size_t offset) {
    return Global<T>(reinterpret_cast<std::uintptr_t>(object) + offset);
}

template<std::uintptr_t Address, typename Result = void, typename... Args>
Result Call(Args... args) {
    return reinterpret_cast<Result (__cdecl*)(Args...)>(Address)(args...);
}

template<std::uintptr_t Address, typename Result = void, typename... Args>
Result Method(void* self, Args... args) {
    return reinterpret_cast<Result (__thiscall*)(void*, Args...)>(Address)(self, args...);
}

inline Entity* Player() { return Call<0x56E210, Entity*>(-1); }
inline Entity* PlayerVehicle() { return Call<0x56E0D0, Entity*>(-1, false); }
inline Entity* Driver(const Entity* vehicle) { return Field<Entity*>(vehicle, 0x460); }
inline Matrix* EntityMatrix(const Entity* entity) { return Field<Matrix*>(entity, 0x14); }
inline Vec3 Position(const Entity* entity) {
    const auto* matrix = EntityMatrix(entity);
    return matrix ? matrix->position : Field<Vec3>(entity, 0x04);
}
inline Vec2 ScreenSize() {
    return {static_cast<float>(Global<int>(0xC17044)), static_cast<float>(Global<int>(0xC17048))};
}

inline bool Trace(const Vec3& start, const Vec3& end, Collision& hit, Entity*& entity, bool vehicles) {
    using ProcessLineOfSight = bool (__cdecl*)(const Vec3&, const Vec3&, Collision&, Entity*&,
                                              bool, bool, bool, bool, bool, bool, bool, bool);
    return reinterpret_cast<ProcessLineOfSight>(0x56BA00)(
        start, end, hit, entity, true, vehicles, false, true, true, false, false, false);
}

inline void Teleport(Entity* entity, Vec3 destination) {
    const auto table = Field<void**>(entity, 0);
    using TeleportFn = void (__thiscall*)(Entity*, Vec3, bool);
    reinterpret_cast<TeleportFn>(table[14])(entity, destination, false);
}

} // namespace gta
