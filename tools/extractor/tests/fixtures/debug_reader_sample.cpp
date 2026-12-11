#include <cstdint>

namespace game {

struct Vec3 {
    float x;
    float y;
    float z;
};

template <typename T> struct Handle {
    T*       ptr;
    uint32_t generation;
};

class Actor {
public:
    Actor();
    virtual ~Actor();
    virtual int execute(int frame);
    static int count();

    Vec3          position;
    Handle<Actor> parent;
    const char*   name;
    int16_t       action;
    uint8_t       flags[4];

private:
    static int s_count;
};

struct Cow : Actor {
    int execute(int frame) override;
    double milk;
    union {
        int   as_int;
        float as_float;
    } mood;
};

int Actor::s_count = 0;

Actor::Actor() : position{}, parent{}, name("actor"), action(0), flags{} { ++s_count; }
Actor::~Actor() { --s_count; }
int Actor::execute(int frame) { return frame + action; }
int Actor::count() { return s_count; }
int Cow::execute(int frame) { return Actor::execute(frame) + static_cast<int>(milk) + mood.as_int; }

} // namespace game

static int helper(int v) { return v * 2; }

extern "C" int c_entry(int v) { return helper(v); }

int extra_entry(int v);

int main() {
    game::Cow cow;
    return cow.execute(c_entry(game::Actor::count())) + extra_entry(1);
}
