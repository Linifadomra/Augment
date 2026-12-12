#include <cstdint>

namespace game {

struct Vec3 {
    float x;
    float y;
    float z;
};

struct Camera {
    Vec3     eye;
    Vec3     target;
    float    fov;
    uint16_t flags;

    float aspect(int width, int height) const;
};

float Camera::aspect(int width, int height) const { return height ? static_cast<float>(width) / height : fov; }

} // namespace game

namespace {

struct Handle {
    int slot;
};

int resolve(const Handle& h) { return h.slot + 1; }

} // namespace

int extra_entry(int v) {
    game::Camera cam{};
    Handle       h{v};
    return resolve(h) + static_cast<int>(cam.aspect(v, 2));
}
