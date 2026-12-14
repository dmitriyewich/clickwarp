#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <intrin.h>

#include "gta.h"

static_assert(sizeof(void*) == 4, "clickwarp requires Win32.");
#ifndef _DEBUG
extern "C" int _fltused = 0;
#pragma function(memcpy, memset)
extern "C" void* __cdecl memcpy(void* dst, const void* src, std::size_t size) {
    __movsb(static_cast<unsigned char*>(dst), static_cast<const unsigned char*>(src), size);
    return dst;
}
extern "C" void* __cdecl memset(void* dst, int value, std::size_t size) {
    __stosb(static_cast<unsigned char*>(dst), static_cast<unsigned char>(value), size);
    return dst;
}
#endif

namespace {

using namespace gta;

enum class Landing : std::uint8_t { None, Direct, Probed };

struct Target {
    Vec3 point;
    Vec3 normal;
    Entity* vehicle;
    Landing landing;
};

constexpr int kNoSeat = -2;
constexpr int kDriverSeat = -1;

struct Ray {
    Vec3 origin;
    Vec3 direction;
};

struct Color { std::uint8_t r, g, b, a; };
struct Rect { float left, bottom, right, top; };

constexpr std::uintptr_t kMouseCall = 0x541DD7;
constexpr std::uintptr_t kEndFrameCall = 0x53EBF5;
constexpr std::uintptr_t kUpdateMouse = 0x53F3C0;
constexpr std::uintptr_t kEndFrame = 0x7EE180;
constexpr Color kHitColor{102, 234, 255, 255};
constexpr Color kVehicleColor{255, 208, 112, 255};
constexpr Color kMissColor{255, 255, 255, 255};
constexpr Color kShadow{0, 0, 0, 255};

bool g_active;
bool g_leftDown;
bool g_middleDown;
bool g_captureLeft;
bool g_captureRight;
bool g_captureMiddle;
Vec2 g_cursor;

float Clamp(float value, float low, float high) {
    return value < low ? low : value > high ? high : value;
}

bool GameplayOwnsMouse() {
    // SA:MP disables the mouse mapping or GTA cursor recentering in its cursor modes.
    const auto window = Global<HWND>(0xC8CF88);
    return Global<int>(0xC8D4C0) == 9
        && !Global<bool>(0xBA67A4) && !Global<bool>(0xB7CB49) && !Global<bool>(0xB7CB48)
        && !Global<bool>(0xB5F851) && !Global<bool>(0xB5F852)
        && Global<std::uint8_t>(0xA43088) != 1 && !Global<std::int16_t>(0xB72EC8)
        && Global<std::uint8_t>(0x541DF5) != 0x90
        && !(Global<std::uint8_t>(0x6194A0) == 0xC3 && GetModuleHandleW(L"samp.dll"))
        && window && window == GetForegroundWindow() && !IsIconic(window);
}

bool CameraRay(RwCamera* camera, const Vec2& cursor, Ray& ray, float& depth) {
    if (!camera || Field<int>(camera, 0x14) != 1) return false;
    auto* frame = Field<RwFrame*>(camera, 0x04);
    if (!frame) return false;
    const auto& matrix = *Call<0x7F0990, RwMatrix*>(frame);
    const auto view = Field<Vec2>(camera, 0x68);
    const auto offset = Field<Vec2>(camera, 0x78);
    // RenderWare's camera right vector points toward the left side of the image.
    const auto right = (1.0f - 2.0f * cursor.x) * view.x + offset.x;
    const auto up = (1.0f - 2.0f * cursor.y) * view.y - offset.y;
    ray.origin = matrix.position - matrix.right * offset.x + matrix.up * offset.y;
    ray.direction = matrix.at + matrix.right * right + matrix.up * up;
    depth = Clamp(Field<float>(camera, 0x84), 0.0f, 700.0f);
    return depth > 0.0f && view.x > 0.0f && view.y > 0.0f;
}

struct BoundSphere {
    Vec3 center;
    float radius;
};

const BoundSphere* CollisionSphere(Entity* vehicle) {
    const auto* model = Method<0x535300, const void*>(vehicle);
    return model ? &Field<BoundSphere>(model, 0x18) : nullptr;
}

float CollisionRadius(const BoundSphere* sphere) {
    return sphere ? Clamp(sphere->radius, 0.6f, 20.0f) : 1.0f;
}

void Aim(RwCamera* camera, const Vec2& cursor, Entity* ped, Entity* ownVehicle, Target& target) {
    // Geometry is valid only when there is ground or a vehicle hit.
    target.vehicle = nullptr;
    target.landing = Landing::None;
    Ray ray;
    float depth;
    if (!CameraRay(camera, cursor, ray, depth)) return;

    struct IgnoreSelf {
        Entity*& slot = Global<Entity*>(0xB7CD68);
        Entity* previous = slot;
        explicit IgnoreSelf(Entity* entity) { slot = entity; }
        ~IgnoreSelf() { slot = previous; }
    } ignore(ownVehicle ? ownVehicle : ped);

    Collision hit;
    Entity* entity = nullptr;
    if (!Trace(ray.origin, ray.origin + ray.direction * depth, hit, entity, true) || !entity) return;

    auto* vehicle = (Field<std::uint8_t>(entity, 0x36) & 7) == 2 ? entity : nullptr;
    target.point = hit.point;
    target.normal = hit.normal;
    target.vehicle = vehicle;
    const bool direct = hit.normal.z >= 0.5f;
    if (direct && !vehicle) {
        target.landing = Landing::Direct;
        return;
    }

    Vec3 from, to;
    if (vehicle) {
        const auto* sphere = CollisionSphere(vehicle);
        const auto radius = CollisionRadius(sphere);
        auto center = Position(vehicle);
        if (const auto* matrix = EntityMatrix(vehicle); sphere && matrix) {
            center = center + matrix->right * sphere->center.x + matrix->forward * sphere->center.y
                      + matrix->up * sphere->center.z;
        }
        // A fixed query on the same body keeps the landing point stable across panels.
        const Vec3 extent{0.0f, 0.0f, radius + 0.1f};
        if (Trace(center + extent, center - extent, hit, entity, true)
                && entity == vehicle && hit.normal.z >= 0.5f) {
            target = {hit.point, hit.normal, vehicle, Landing::Probed};
            return;
        }
        if (direct) {
            target.landing = Landing::Direct;
            return;
        }

        auto away = ray.origin - center;
        away.z = 0.0f;
        auto length = Sqrt(Dot(away, away));
        if (length <= 0.01f) {
            away.x = 1.0f;
            away.y = 0.0f;
            length = 1.0f;
        }
        const auto clearance = ownVehicle ? CollisionRadius(CollisionSphere(ownVehicle)) : 0.45f;
        const auto probe = center + away * ((radius + clearance) / length);
        from = {probe.x, probe.y, probe.z + 1.0f};
        to = {probe.x, probe.y, probe.z - 12.0f};
    } else {
        const auto probe = target.point - target.normal * 0.1f;
        from = {probe.x, probe.y, target.point.z + 300.0f};
        to = {probe.x, probe.y, target.point.z - 0.35f};
    }
    if (Trace(from, to, hit, entity, false) && hit.normal.z >= 0.5f)
        target = {hit.point, hit.normal, vehicle, Landing::Probed};
}

int AvailableSeat(Entity* vehicle) {
    if (!vehicle || Field<float>(vehicle, 0x4C0) <= 0.0f) return kNoSeat;
    if (!Driver(vehicle)) return kDriverSeat;
    const auto capacity = Field<std::uint8_t>(vehicle, 0x488);
    const auto& passengers = Field<Entity*[8]>(vehicle, 0x464);
    for (int i = 0; i < capacity && i < 8; ++i) {
        if (passengers[i]) continue;
        // Buses assign their first free passenger slot inside the entry task.
        if (Field<std::uint8_t>(vehicle, 0x429) & 2) return 8;
        const auto door = Call<0x64F190, int>(vehicle, i);
        if (door >= 0 && Call<0x64F1E0, int>(vehicle, door) == i) return door;
    }
    return kNoSeat;
}

bool LeaveVehicle(Entity* ped, Entity* vehicle) {
    const auto door = Call<0x64F110, int>(vehicle, ped);
    if (door < 0) return false;

    alignas(4) std::uint8_t task[0x18];
    Method<0x6478B0>(task, vehicle, door, false);
    Method<0x647D10, bool>(task, ped);
    Method<0x647950>(task);
    return !PlayerVehicle();
}

bool EnterVehicle(Entity* ped, Entity* vehicle, int door) {
    auto* intelligence = Field<void*>(ped, 0x47C);
    if (!intelligence) return false;
    Method<0x601640>(intelligence, false);
    if (auto* current = PlayerVehicle(); current && !LeaveVehicle(ped, current)) return false;

    alignas(4) std::uint8_t task[0x20];
    bool entered;
    if (door == kDriverSeat) {
        Method<0x6470E0>(task, vehicle, static_cast<void*>(nullptr));
        task[0x18] = 1;
        entered = Method<0x64B950, bool>(task, ped);
        Method<0x647170>(task);
    } else {
        Method<0x646FE0>(task, vehicle, door, static_cast<void*>(nullptr));
        task[0x1C] = 1;
        entered = Method<0x64B5D0, bool>(task, ped);
        Method<0x647080>(task);
    }
    if (!entered || PlayerVehicle() != vehicle) return false;
    Method<0x50BAB0>(reinterpret_cast<void*>(0xB6F028));
    return true;
}

void AlignRoadVehicle(Entity* vehicle, const Vec3& up) {
    const auto appearance = Method<0x6D1080, int>(vehicle);
    auto* matrix = EntityMatrix(vehicle);
    if (!matrix || (appearance != 1 && appearance != 2)) return;

    auto right = Cross(matrix->forward, up);
    auto lengthSquared = Dot(right, right);
    if (!(lengthSquared > 0.0001f)) {
        // At a vertical pitch, preserve the lateral axis in the landing plane.
        right = matrix->right - up * Dot(matrix->right, up);
        lengthSquared = Dot(right, right);
        if (!(lengthSquared > 0.0001f)) return;
    }
    const auto unitRight = right * (1.0f / Sqrt(lengthSquared));
    const auto forward = Cross(up, unitRight);

    Call<0x563280>(vehicle); // Remove using the old bounds before changing the basis.
    matrix->right = unitRight;
    matrix->forward = forward;
    matrix->up = up;
    Method<0x446F90>(vehicle);
    Method<0x532B00>(vehicle);
    Call<0x563220>(vehicle);
}

bool Warp(Entity* ped, Entity* ownVehicle, const Target& target, bool wantsSeat) {
    if (wantsSeat && target.vehicle && target.vehicle != ownVehicle) {
        const auto door = AvailableSeat(target.vehicle);
        if (door != kNoSeat && EnterVehicle(ped, target.vehicle, door)) return true;
        ownVehicle = PlayerVehicle();
    }
    if (target.landing == Landing::None) return false;

    auto* entity = ownVehicle ? ownVehicle : ped;
    auto destination = target.point;
    if (ownVehicle) {
        using HeightFn = float (__thiscall*)(Entity*);
        auto height = reinterpret_cast<HeightFn>(Field<void**>(entity, 0)[53])(entity);
        destination.z += Clamp(height, 0.25f, 5.0f) + 0.2f;
    } else {
        destination.z += 1.0f;
    }
    using HasCollisionLoaded = bool (__cdecl*)(const Vec3&, int);
    if (!reinterpret_cast<HasCollisionLoaded>(0x410CE0)(destination, Global<int>(0xB72914)))
        Call<0x40ED80>(&destination);

    Teleport(entity, destination);
    if (ownVehicle) AlignRoadVehicle(ownVehicle, target.normal);
    return true;
}

void CaptureMouse(Mouse& mouse, bool left, bool right, bool middle, bool movement) {
    auto& old = Global<Mouse>(0xB7342C);
    if (left) mouse.left = old.left = 0;
    if (right) mouse.right = old.right = 0;
    if (middle) mouse.middle = old.middle = 0;
    if (movement) {
        mouse.x = mouse.y = old.x = old.y = 0.0f;
        mouse.wheelUp = mouse.wheelDown = old.wheelUp = old.wheelDown = 0;
        mouse.wheel = old.wheel = 0.0f;
    }
}

void __fastcall UpdateMouse(Pad* pad, void*) {
    reinterpret_cast<void (__thiscall*)(Pad*)>(kUpdateMouse)(pad);
    auto& mouse = Global<Mouse>(0xB73418);
    // A failed poll leaves the previous raw state intact, even after we clear the game state.
    const auto& raw = Global<Mouse>(0xB73404);
    const bool left = raw.left != 0;
    const bool right = raw.right != 0;
    const bool middle = raw.middle != 0;
    const bool click = left && !g_leftDown;
    const bool toggle = middle && !g_middleDown;
    g_leftDown = left;
    g_middleDown = middle;

    // Outside selection, only drain a captured button until its physical release.
    if (!g_active && !toggle && !g_captureLeft && !g_captureRight && !g_captureMiddle) return;

    const bool wasActive = g_active;
    auto* ped = GameplayOwnsMouse() && !Field<std::uint16_t>(pad, 0x10E) ? Player() : nullptr;
    if (!ped || !Method<0x5E0170, bool>(ped)) {
        // Pass menu input through and drain buttons held across the transition on resume.
        g_captureLeft = left && (g_captureLeft || wasActive);
        g_captureRight = right && (g_captureRight || wasActive);
        g_captureMiddle = middle && (g_captureMiddle || wasActive);
        g_active = false;
        return;
    }
    if (toggle) {
        g_active = !g_active;
        if (g_active) g_cursor = {0.5f, 0.5f};
    }

    if (g_active && wasActive) {
        const auto size = ScreenSize();
        if (size.x > 0.0f && size.y > 0.0f) {
            const auto dx = Global<bool>(0xBA6744) ? -mouse.x : mouse.x;
            const auto dy = Global<bool>(0xBA6745) ? -mouse.y : mouse.y;
            g_cursor.x = Clamp(g_cursor.x + dx / size.x, 0.0f, 1.0f);
            g_cursor.y = Clamp(g_cursor.y + dy / size.y, 0.0f, 1.0f);
        }
        if (click) {
            auto* vehicle = PlayerVehicle();
            Target target;
            Aim(Global<RwCamera*>(0xC1703C), g_cursor, ped, vehicle, target);
            if (Warp(ped, vehicle, target, right)) g_active = false;
        }
    }

    const bool capturedFrame = wasActive || g_active;
    CaptureMouse(mouse, g_captureLeft || capturedFrame, g_captureRight || capturedFrame,
                 g_captureMiddle || capturedFrame, capturedFrame);
    g_captureLeft = left && (g_captureLeft || capturedFrame);
    g_captureRight = right && (g_captureRight || capturedFrame);
    g_captureMiddle = middle && (g_captureMiddle || capturedFrame);
}

void Rectangle(float left, float top, float right, float bottom, const Color& color) {
    using DrawRectFn = void (__cdecl*)(const Rect&, const Color&);
    reinterpret_cast<DrawRectFn>(0x727B60)(Rect{left, bottom, right, top}, color);
}

void DrawSquare(float x, float y, float radius, const Color& color) {
    Rectangle(x - radius, y - radius, x + radius, y + radius, color);
}

void DrawCross(float x, float y, float radius, float width, const Color& color) {
    Rectangle(x - radius, y - width, x + radius, y + width, color);
    Rectangle(x - width, y - radius, x + width, y + radius, color);
}

void DrawLabels(float x, float y, float width, float scale, const Color& color,
                const Vec3& point, const Vec3& player, bool seat) {
    char distance[24];
    auto* label = distance + sizeof(distance);
    *--label = '\0';
    *--label = 'm';
    *--label = ' ';
    const auto delta = point - player;
    auto digits = _mm_cvttss_si32(_mm_set_ss(Sqrt(Dot(delta, delta)) * 100.0f + 0.5f));
    for (int digit = 0; digit < 2; ++digit) {
        *--label = static_cast<char>('0' + digits % 10);
        digits /= 10;
    }
    *--label = '.';
    do {
        *--label = static_cast<char>('0' + digits % 10);
        digits /= 10;
    } while (digits);

    // CFontDetails and CFontRenderState are contiguous in GTA 1.0 US.
    struct FontState { std::uint8_t bytes[0x40 + 0x30]; };
    auto& fontState = Global<FontState>(0xC71A60);
    const auto saved = fontState;
    struct FontFlags { std::uint8_t extraSymbol, newLine; };
    auto& fontFlags = Global<FontFlags>(0xC71A54);
    const auto savedFlags = fontFlags;
    Call<0x719380>(0.37f * scale, 0.75f * scale);
    Call<0x719420>(0.0f);
    Call<0x719490>(static_cast<short>(1));
    Call<0x7194D0>(width);
    Call<0x719500>(255.0f);
    Call<0x719430>(color);
    Call<0x719510>(kShadow);
    Call<0x719590>(static_cast<short>(1));
    Call<0x7195B0>(true);
    Call<0x7195C0>(false, false);
    Call<0x719600>(false);
    Call<0x719610>(static_cast<std::uint8_t>(1));
    Call<0x71A700>(x, y, static_cast<const char*>(label));
    if (seat) Call<0x71A700>(x, y + 18.0f * scale, "RMB + LMB: Enter vehicle");
    Call<0x71A210>();
    fontState = saved;
    fontFlags = savedFlags;
}

class OverlayRenderStates {
    enum State : int { TextureRaster = 1, ZTest = 6, ZWrite = 8, TextureFilter = 9, VertexAlpha = 12 };
    using StateFn = int (__cdecl*)(State, void*);

    static constexpr State kStates[] = {TextureRaster, ZTest, ZWrite, TextureFilter, VertexAlpha};
    void* values_[5]{};
    unsigned saved_ = 0;
    StateFn set_ = nullptr;

public:
    OverlayRenderStates() {
        const auto* engine = Global<void*>(0xC97B24);
        if (!engine) return;
        set_ = Field<StateFn>(engine, 0x20);
        const auto get = Field<StateFn>(engine, 0x24);
        if (!get || !set_) return;
        for (unsigned i = 0; i < sizeof(kStates) / sizeof(*kStates); ++i) {
            if (!get(kStates[i], &values_[i])) continue;
            saved_ |= 1u << i;
            if (kStates[i] == ZTest || kStates[i] == ZWrite) set_(kStates[i], nullptr);
        }
    }

    ~OverlayRenderStates() {
        for (unsigned i = 0; i < sizeof(kStates) / sizeof(*kStates); ++i) {
            if (saved_ & (1u << i)) set_(kStates[i], values_[i]);
        }
    }
};

bool ProjectLanding(RwCamera* camera, const Vec3& point, const Vec2& size, Vec2& pixel) {
    // RenderWare builds this normalized projection in CameraBeginUpdate, including view offsets.
    const auto& view = Field<RwMatrix>(camera, 0x20);
    const auto projected = view.right * point.x + view.up * point.y + view.at * point.z + view.position;
    if (!(projected.z > Field<float>(camera, 0x80) && projected.z < Field<float>(camera, 0x84))) return false;
    const auto depthScale = 1.0f / projected.z;
    pixel = {projected.x * depthScale * size.x, projected.y * depthScale * size.y};
    return pixel.x >= 0.0f && pixel.x <= size.x && pixel.y >= 0.0f && pixel.y <= size.y;
}

void DrawCursor(RwCamera* camera) {
    auto* ped = GameplayOwnsMouse() ? Player() : nullptr;
    if (!ped) {
        g_active = false;
        return;
    }
    auto* vehicle = PlayerVehicle();
    auto* self = vehicle ? vehicle : ped;
    Target target;
    Aim(camera, g_cursor, ped, vehicle, target);
    const bool seat = AvailableSeat(target.vehicle) != kNoSeat;
    const bool ground = target.landing != Landing::None;
    const auto& color = seat && g_captureRight ? kVehicleColor : ground || seat ? kHitColor : kMissColor;

    const auto size = ScreenSize();
    if (size.x <= 0.0f || size.y <= 0.0f) return;
    const auto scale = Clamp(size.y / 1080.0f, 0.75f, 2.0f);
    const auto x = Clamp(g_cursor.x * size.x, 1.0f, size.x - 1.0f);
    const auto y = Clamp(g_cursor.y * size.y, 1.0f, size.y - 1.0f);

    const OverlayRenderStates renderStates;
    DrawCross(x, y, 9.0f * scale, 2.0f * scale, kShadow);
    DrawCross(x, y, 8.0f * scale, 1.0f * scale, color);
    if (ground) {
        // Direct hits are already at the cursor. Project any separately resolved landing point.
        Vec2 screen{x, y};
        if (target.landing == Landing::Direct || ProjectLanding(camera, target.point, size, screen)) {
            const auto r = 3.0f * scale;
            DrawSquare(screen.x, screen.y, r, kShadow);
            DrawSquare(screen.x, screen.y, r * 0.6f, color);
        }
    }
    if (ground || seat) {
        DrawLabels(Clamp(x + 13.0f * scale, 0.0f, size.x - (seat ? 185.0f : 72.0f) * scale),
                   Clamp(y + 5.0f * scale, 0.0f, size.y - (seat ? 41.0f : 23.0f) * scale),
                   size.x, scale, color, seat && g_captureRight ? Position(target.vehicle) : target.point,
                   Position(self), seat);
    }
}

RwCamera* __cdecl EndFrame(RwCamera* camera) {
    if (g_active) DrawCursor(camera);
    return Call<kEndFrame, RwCamera*>(camera);
}

bool MatchesCall(std::uintptr_t site, std::uintptr_t target) {
    MEMORY_BASIC_INFORMATION memory;
    return VirtualQuery(reinterpret_cast<const void*>(site), &memory, sizeof(memory)) == sizeof(memory)
        && memory.State == MEM_COMMIT && memory.Type == MEM_IMAGE
        && reinterpret_cast<std::uintptr_t>(memory.AllocationBase) == 0x400000
        && !(memory.Protect & (PAGE_NOACCESS | PAGE_GUARD))
        && site + 5 <= reinterpret_cast<std::uintptr_t>(memory.BaseAddress) + memory.RegionSize
        && Global<std::uint8_t>(site) == 0xE8
        && Global<std::uint32_t>(site + 1) == target - (site + 5);
}

bool ChangeCall(std::uintptr_t site, std::uintptr_t target) {
    auto* displacement = reinterpret_cast<std::uint32_t*>(site + 1);
    DWORD previous;
    if (!VirtualProtect(displacement, sizeof(*displacement), PAGE_EXECUTE_READWRITE, &previous)) return false;
    *displacement = target - (site + 5);
    FlushInstructionCache(GetCurrentProcess(), displacement, sizeof(*displacement));
    VirtualProtect(displacement, sizeof(*displacement), previous, &previous);
    return true;
}

void RestoreCall(std::uintptr_t site, std::uintptr_t hook, std::uintptr_t original) {
    if (MatchesCall(site, hook)) ChangeCall(site, original);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved) {
    const auto mouseHook = reinterpret_cast<std::uintptr_t>(&UpdateMouse);
    const auto frameHook = reinterpret_cast<std::uintptr_t>(&EndFrame);
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(dll);
        if (MatchesCall(kMouseCall, kUpdateMouse) && MatchesCall(kEndFrameCall, kEndFrame)
                && ChangeCall(kEndFrameCall, frameHook) && !ChangeCall(kMouseCall, mouseHook)) {
            RestoreCall(kEndFrameCall, frameHook, kEndFrame);
        }
    } else if (reason == DLL_PROCESS_DETACH && !reserved) {
        RestoreCall(kMouseCall, mouseHook, kUpdateMouse);
        RestoreCall(kEndFrameCall, frameHook, kEndFrame);
    }
    return TRUE;
}
