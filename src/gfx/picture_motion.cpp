#include "gfx/picture_motion.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <utility>

namespace b2::gfx {

namespace {

using View = std::array<float, 12>;

constexpr u32 kBoneRows = 3;

// Numbers packed in a word and memory that nobody wrote are not values that something can move through
bool is_value(float v) { return v == 0.0f || (std::isnormal(v) && std::abs(v) < 1e9f); }

float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// A turn and a place, with nothing made larger or smaller and (0, 0, 0, 1) at the end
bool is_camera(const float* m) {
    if (m[12] != 0.0f || m[13] != 0.0f || m[14] != 0.0f || m[15] != 1.0f) return false;
    if (m[0] == 1.0f && m[5] == 1.0f && m[10] == 1.0f) return false;
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    return near(dot3(m, m), 1) && near(dot3(m + 4, m + 4), 1) && near(dot3(m + 8, m + 8), 1) && near(dot3(m, m + 4), 0) &&
           near(dot3(m, m + 8), 0) && near(dot3(m + 4, m + 8), 0);
}

// What the camera did between two pictures. It turned at most 7 degrees, and the cuts turned it 10 degrees or more.
struct CameraStep {
    bool turned_little;
    std::array<float, 3> moved;  // In metres
};

CameraStep camera_step(const View& now, const View& before) {
    CameraStep step{};
    float turn = 0;
    for (u32 r = 0; r < 12; r += 4) {
        turn += dot3(&now[r], &before[r]);
        for (u32 c = 0; c < 3; ++c) step.moved[c] += before[r + c] * before[r + 3] - now[r + c] * now[r + 3];
    }
    constexpr float kTurn = 1.0f + 2.0f * 0.9877f;  // 9 degrees
    step.turned_little = turn > kTurn;
    return step;
}

// On foot the camera moves up to 1.6 m in a step. In flight, or on something that falls, it is up to 22 m, but the steps go on
// the same way, and not many times faster. A cut that hardly turns the camera is not like the step before.
constexpr float kFlight = 4.0f;
bool goes_on(const std::array<float, 3>& moved, const std::array<float, 3>& moved_before) {
    constexpr float kWay = 0.9f, kFaster = 3.0f;
    const float now = dot3(moved.data(), moved.data()), before = dot3(moved_before.data(), moved_before.data()),
                both = dot3(moved.data(), moved_before.data());
    return both > 0.0f && both * both > kWay * kWay * now * before && now < kFaster * kFaster * before && before < kFaster * kFaster * now;
}

// From what a camera sees to what another one does
View from_to(const View& before, const View& now) {
    View v;
    for (u32 r = 0; r < 12; r += 4) {
        for (u32 c = 0; c < 3; ++c) v[r + c] = dot3(&now[r], &before[c * 4]);
        v[r + 3] = now[r + 3] - (v[r] * before[3] + v[r + 1] * before[7] + v[r + 2] * before[11]);
    }
    return v;
}

// What is no matrix, like the colour or the time of an effect, can jump in each step by more than there is from a thing to the
// next one. It only tells apart those that are in the same place.
float no_place(float d) { return 0.02f * d / (1.0f + d); }

// A few values of each of many things, side by side, to tell at once which of them are too far from another thing
class SideBySide {
public:
    SideBySide() = default;
    SideBySide(usize things, usize values) : things_(things), was_(things * values), seen_(things * values), known_(things) {}
    // As it was, or goes on, and how the camera would see it now. One that is not set can be anywhere.
    void set(usize thing, const std::vector<float>& was, const std::vector<float>& seen) {
        known_[thing] = 1;
        for (usize v = 0; v < was.size(); ++v) {
            was_[v * things_ + thing] = was[v];
            seen_[v * things_ + thing] = seen[v];
        }
    }
    // How far each one is at least, like `matrix_distance` for a matrix with all its values read
    void matrix_distances(const std::vector<float>& now, const float* along, std::vector<float>& out) const {
        std::vector<float> still(things_), with(things_), seen(things_);
        for (usize v = 0; v < 12; ++v) {
            const float is = now[v], way = along && v % 4 == 3 ? along[v / 4] : 0.0f;
            const float *a = was_.data() + v * things_, *b = seen_.data() + v * things_;
            float *s = still.data(), *w = with.data(), *c = seen.data();
            for (usize i = 0; i < things_; ++i) s[i] += std::abs(is - a[i]);
            for (usize i = 0; i < things_; ++i) w[i] += std::abs(is - a[i] - way);
            for (usize i = 0; i < things_; ++i) c[i] += std::abs(is - b[i]);
        }
        out.resize(things_);
        for (usize i = 0; i < things_; ++i) out[i] = known_[i] * std::min(still[i], std::min(with[i], seen[i]));
    }
    void other_distances(const std::vector<float>& now, std::vector<float>& out) const {
        out.assign(things_, 0.0f);
        for (usize v = 0; v < now.size(); ++v) {
            const float is = now[v], *a = was_.data() + v * things_;
            float* o = out.data();
            for (usize i = 0; i < things_; ++i) o[i] += no_place(std::abs(is - a[i]));
        }
        for (usize i = 0; i < things_; ++i) out[i] *= known_[i];
    }

private:
    usize things_ = 0;
    std::vector<float> was_, seen_, known_;
};

// How far a matrix is from what it was. One with the camera in it goes with the camera, and of a row of posts each one can be
// where the next one was seen. In a flight, `along` is how far the camera moved, and what goes with it has moved as much.
// `read` tells if the shaders read a value of it.
float matrix_distance(const float* now, const float* before, const std::optional<View>& turned, const float* along, const auto& read) {
    float still = 0, seen = 0;
    for (u32 k = 0; k < 12; ++k) {
        if (read(k)) still += std::abs(now[k] - before[k]);
    }
    if (along) {
        float with = 0;
        for (u32 k = 0; k < 12; ++k) {
            if (read(k)) with += std::abs(now[k] - before[k] - (k % 4 == 3 ? along[k / 4] : 0.0f));
        }
        still = std::min(still, with);
    }
    if (!turned) return still;
    for (u32 r = 0; r < 12; r += 4) {
        const float* v = turned->data() + r;
        for (u32 c = 0; c < 4; ++c) {
            if (!read(r + c)) continue;
            const float was = v[0] * before[c] + v[1] * before[4 + c] + v[2] * before[8 + c] + (c == 3 ? v[3] : 0.0f);
            seen += std::abs(now[r + c] - was);
        }
    }
    return std::min(still, seen);
}

// The square of the cosine of the angle that is the furthest from a right one
float worst_angle(const float* a, const float* b, const float* c) {
    const float aa = dot3(a, a), bb = dot3(b, b), cc = dot3(c, c), ab = dot3(a, b), ac = dot3(a, c), bc = dot3(b, c);
    if (aa <= 0.0f || bb <= 0.0f || cc <= 0.0f) return 1.0f;
    return std::max({ab * ab / (aa * bb), ac * ac / (aa * cc), bc * bc / (bb * cc)});
}

// Something made longer in one direction has the right angles only between the columns, or only between the rows
float matrix_error(const float* m) {
    const float columns[3][3] = {{m[0], m[4], m[8]}, {m[1], m[5], m[9]}, {m[2], m[6], m[10]}};
    return std::min(worst_angle(m, m + 4, m + 8), worst_angle(columns[0], columns[1], columns[2]));
}

// How many rows of 4 values from `m` on are a matrix that says where something is or how it is seen. 0 if they are anything else.
u32 matrix_rows(const float* m, u32 available) {
    if (available < 3 || !std::all_of(m, m + 12, is_value)) return 0;
    const float x = dot3(m, m), y = dot3(m + 4, m + 4), z = dot3(m + 8, m + 8);
    if (x < 1e-14f || y < 1e-14f || z < 1e-14f) return 0;
    const bool fourth = available >= 4 && std::all_of(m + 12, m + 16, is_value);
    if (fourth) {
        const float w = dot3(m + 12, m + 12), zw = dot3(m + 8, m + 12);
        if (w > 1e-14f && zw * zw > 0.9999f * z * w) return 4;  // Perspective: both are the direction the camera looks in
    }
    if (matrix_error(m) >= 0.04f) return 0;
    return fourth && m[12] == 0.0f && m[13] == 0.0f && m[14] == 0.0f && m[15] == 1.0f ? 4 : 3;
}

// Whether the matrix starts one or two rows after `m`. Other values before it can look like the first row of it, like the margins
// of the shadows before that of the light, or the time of an effect before that of the camera. The real one has its fourth row or
// much better right angles.
constexpr u32 kRowsAhead = 6;
bool starts_later(const float* m, u32 available) {
    if (matrix_rows(m, std::min(available, 4u)) != 3) return false;
    constexpr float kExact = 1e-9f;
    const float error = matrix_error(m);
    for (u32 k = 1; k <= 2 && k + 3 <= available; ++k) {
        const u32 n = matrix_rows(m + k * 4, std::min(available - k, 4u));
        if (n == 0) continue;
        if (const float e = matrix_error(m + k * 4); n == 4 ? e <= error + kExact : e + kExact < 0.01f * error) return true;
    }
    return false;
}

// How many of the rows from `row` on the shaders read
u32 rows_read(u64 read, u32 row, u32 rows) {
    u32 n = 0;
    while (n < kRowsAhead && row + n < rows && (read >> std::min(row + n, 63u) & 1u)) ++n;
    return n;
}

// Whether three values are where something is, or the way the light goes, as the camera sees it: they changed as the camera did
bool goes_with_camera(const float* now, const float* before, const std::optional<View>& turned) {
    if (!turned || !std::all_of(now, now + 3, is_value) || !std::all_of(before, before + 3, is_value)) return false;
    float changed = 0, way = 0, place = 0;
    for (u32 r = 0; r < 3; ++r) {
        const float* v = turned->data() + r * 4;
        const float d = now[r] - dot3(v, before);
        changed += (now[r] - before[r]) * (now[r] - before[r]);
        way += d * d;
        place += (d - v[3]) * (d - v[3]);
    }
    return std::min(way, place) < 0.01f * changed;
}

// The point that three rows of a matrix take to 0. With those of a camera, where it is.
bool zero_point(const float* a, const float* b, const float* c, float* out) {
    const auto cross = [](const float* p, const float* q, float* r) {
        r[0] = p[1] * q[2] - p[2] * q[1];
        r[1] = p[2] * q[0] - p[0] * q[2];
        r[2] = p[0] * q[1] - p[1] * q[0];
    };
    float bc[3], ca[3], ab[3];
    cross(b, c, bc);
    cross(c, a, ca);
    cross(a, b, ab);
    const float det = dot3(a, bc);
    if (det * det <= 1e-6f * dot3(a, a) * dot3(b, b) * dot3(c, c)) return false;
    for (u32 i = 0; i < 3; ++i) out[i] = -(bc[i] * a[3] + ca[i] * b[3] + ab[i] * c[3]) / det;
    return true;
}

// Whether what a matrix places can have gone from one place to the other in a step of the game, instead of just being there.
// The bones of something that did can have turned any way. `flight` is how far the camera moved, if it was far: what goes with
// it moves as much, and so does what is given as the camera sees it.
bool is_movement(const float* now, const float* before, u32 rows, float flight, bool any_turn = false) {
    const float metres = 8.0f + flight;
    const bool perspective = rows == 4 && dot3(now + 12, now + 12) > 0.0f;
    const u32 last = perspective ? 12 : 8;
    for (const u32 r : {0u, 4u, last}) {  // Up to 60 degrees and twice the size
        const float a = dot3(now + r, now + r), b = dot3(before + r, before + r), d = dot3(now + r, before + r);
        if (a > 4.0f * b || b > 4.0f * a) return false;
        if (!any_turn && (d <= 0.0f || d * d < 0.25f * a * b)) return false;
    }
    if (!perspective) {
        const float moved[3] = {now[3] - before[3], now[7] - before[7], now[11] - before[11]};
        if (dot3(moved, moved) < metres * metres) return true;
    }
    // What turns around a point far from it, as all does around the camera, moves less than its numbers do
    float p[3], q[3];
    if (!zero_point(now, now + 4, now + last, p) || !zero_point(before, before + 4, before + last, q)) return false;
    const float moved[3] = {p[0] - q[0], p[1] - q[1], p[2] - q[2]};
    return dot3(moved, moved) * dot3(now + last, now + last) < metres * metres;
}

// Whether two rectangles of an effect can be the same one. Another that starts where one ends can be anywhere on the screen.
bool is_same_flat(const float* now, const float* before, u32 rows) {
    const bool perspective = rows == 4 && dot3(now + 12, now + 12) > 0.0f;
    if (perspective && (now[15] <= 0.0f || before[15] <= 0.0f)) return false;
    const float p = perspective ? 1.0f / now[15] : 1.0f, q = perspective ? 1.0f / before[15] : 1.0f;
    for (const u32 r : {0u, 4u}) {
        const float a = std::sqrt(dot3(now + r, now + r)) * p, b = std::sqrt(dot3(before + r, before + r)) * q;
        if (a > 1.3f * b || b > 1.3f * a) return false;
        if (perspective && std::abs(now[r + 3] * p - before[r + 3] * q) > 0.5f * a + 0.2f) return false;
    }
    return true;
}

// A place for a list is a multiple of 16 rows, and what is in it after the end of the list is of something else
u32 sure_rows(u32 rows) { return std::min(rows, std::max(rows, 15u + kBoneRows) - 15u); }

// Every shader of the game that reads a list takes three rows for each number: they are the bones of something. Those that are
// stretched do not look like a matrix.
bool has_bones(const float* m, u32 rows) {
    for (u32 row = 0; row + kBoneRows <= rows; row += kBoneRows) {
        if (matrix_rows(m + row * 4, kBoneRows) != 0) return true;
    }
    return false;
}

// Whether something was put in another place at once, like a cloud that starts again on the other side: it was still, or went
// another way, in the step before
bool is_jump(const std::array<float, 3>& moved, const std::array<float, 3>& moved_before) {
    constexpr float kMetres = 0.4f;
    const float change[3] = {moved[0] - moved_before[0], moved[1] - moved_before[1], moved[2] - moved_before[2]};
    return dot3(change, change) > std::max(kMetres * kMetres, 4.0f * dot3(moved_before.data(), moved_before.data()));
}

}  // namespace

void PictureValues::clear() {
    words_.clear();
    groups_.clear();
    draws_.clear();
    group_at_.clear();
    after_cut_ = false;
    camera_moved_ = {};
}

u32 PictureValues::add_values(u64 place, const u8* data, u32 size, bool stay) {
    const auto [it, fresh] = group_at_.try_emplace(place, static_cast<u32>(groups_.size()));
    if (!fresh) return it->second;
    const u32 first = static_cast<u32>(words_.size()), words = size / 4;
    words_.resize(first + words);
    std::memcpy(words_.data() + first, data, words * 4ull);
    groups_.push_back({place, 0, first, words, stay, true, {}, 0, {}});
    return it->second;
}

void PictureValues::add_reads(u32 group, u64 rows) {
    Group& g = groups_[group];
    for (u64& r : g.reads) g.rows |= r |= rows;
    g.flat = false;
}

void PictureValues::add_draw(u64 kind, u64 mesh, bool flat, const Bound& bound, const Reads& vertex, const Reads& fragment) {
    for (u32 b = 0; b < kBanks; ++b) {
        for (u32 s = 0; s < 2; ++s) {
            const u32 g = bound.bank[s][b];
            if (g == kNone) continue;
            for (u32 k = 0; k < 4; ++k) groups_[g].rows |= groups_[g].reads[k] |= (s == 0 ? vertex : fragment)[b][k];
            groups_[g].flat &= flat;
        }
    }
    draws_.push_back({kind, mesh, flat, bound});
}

bool PictureMotion::match(const PictureValues& before, const PictureValues& now) {
    constexpr u32 kNone = PictureValues::kNone, kBanks = PictureValues::kBanks;
    using Group = PictureValues::Group;
    using Draw = PictureValues::Draw;
    blocks_.clear();
    end_.clear();
    change_.clear();
    bends_.clear();
    same_scene_ = false;

    // The camera of a picture is the one that most of its draws use
    const auto view_of = [](const PictureValues& p) {
        std::unordered_map<u32, u32> uses;
        for (const Draw& d : p.draws_) {
            for (const u32 g : d.bound.bank[0]) {
                if (g != kNone) ++uses[g];
            }
        }
        std::vector<std::pair<View, u32>> seen;
        for (const auto& [g, votes] : uses) {
            const Group& group = p.groups_[g];
            for (u32 at = 0; at + 16 <= std::min(group.words, 64u); at += 16) {
                float m[16];
                std::memcpy(m, p.words_.data() + group.first + at, sizeof(m));
                if (!is_camera(m)) continue;
                View v;
                std::copy_n(m, v.size(), v.begin());
                const auto it = std::ranges::find(seen, v, &std::pair<View, u32>::first);
                if (it == seen.end()) seen.push_back({v, votes});
                else it->second += votes;
            }
        }
        const auto best = std::ranges::max_element(seen, {}, &std::pair<View, u32>::second);
        return best == seen.end() ? std::nullopt : std::optional<View>(best->first);
    };
    if (before.draws_.empty() || now.draws_.empty()) return false;
    const std::optional<View> view = view_of(now), view_before = view_of(before);
    bool same_scene = !view && !view_before, in_flight = false;
    if (view && view_before) {
        if (const CameraStep step = camera_step(*view, *view_before); step.turned_little) {
            now.camera_moved_ = step.moved;
            const bool far = !(dot3(step.moved.data(), step.moved.data()) < kFlight * kFlight);
            in_flight = far && goes_on(step.moved, before.camera_moved_);
            same_scene = !far || in_flight;
        }
    }
    if (!same_scene) {
        now.after_cut_ = true;
        return false;
    }
    const float* along = in_flight ? now.camera_moved_.data() : nullptr;
    const float flight = in_flight ? std::sqrt(dot3(along, along)) : 0.0f;
    const std::optional<View> turned = view ? std::optional<View>(from_to(*view_before, *view)) : std::nullopt;

    // The rows where a matrix starts, in the values that are not a list
    std::vector<u64> starts(before.groups_.size());
    for (u32 j = 0; j < before.groups_.size(); ++j) {
        const Group& h = before.groups_[j];
        for (u32 row = 0; h.rows != ~0ull && row + 3 <= std::min(h.words / 4, 64u);) {
            const bool read = (h.rows >> row & 7u) == 7u;
            const bool matrix = read && matrix_rows(reinterpret_cast<const float*>(before.words_.data() + h.first + row * 4), 3) != 0;
            if (matrix) starts[j] |= 1ull << row;
            row += matrix ? 3 : 1;
        }
    }

    // Whether what the shaders read for two draws of the picture before is the same
    const auto same_values = [&](const Draw& a, const Draw& b) {
        for (u32 s = 0; s < 2; ++s) {
            for (u32 bank = 0; bank < kBanks; ++bank) {
                const u32 i = a.bound.bank[s][bank], j = b.bound.bank[s][bank];
                if (i == j) continue;
                if (i == kNone || j == kNone) return false;
                const Group &g = before.groups_[i], &h = before.groups_[j];
                if (g.words != h.words) return false;
                const u32 all = g.words / 4, rows = g.rows == ~0ull ? sure_rows(all) : std::min(all, 64u);
                for (u32 row = 0; row < rows; ++row) {
                    if (g.rows != ~0ull && !(g.rows >> row & 1u)) continue;
                    for (u32 k = 0; k < 4; ++k) {
                        if (g.reads[k] >> std::min(row, 63u) & 1u && before.words_[g.first + row * 4 + k] != before.words_[h.first + row * 4 + k]) return false;
                    }
                }
            }
        }
        return true;
    };

    struct Part { u32 from = kNone; float distance = 0; };
    std::vector<Part> parts(before.groups_.size());  // The last one of each group: many draws have the same camera, or lamps
    // When `total` and this are more than `limit`, that is all it tells
    const auto group_distance = [&](u32 i, u32 j, float total, float limit) {
        if (i == kNone && j == kNone) return 0.0f;
        if (i == kNone || j == kNone) return std::numeric_limits<float>::infinity();
        if (parts[j].from == i) return parts[j].distance;
        const Group &g = now.groups_[i], &h = before.groups_[j];
        if (g.words != h.words) return std::numeric_limits<float>::infinity();
        const u32 all = g.words / 4, rows = std::min(g.rows == ~0ull ? sure_rows(all) : all, 64u);
        const bool can_go_along = along && g.rows == ~0ull && h.steps.empty();  // Nothing is known of how it moved
        float sum = 0, with = 0;
        for (u32 row = 0; row < rows; ++row) {
            if (!(g.rows >> row & 1u)) continue;
            if (const float least = can_go_along ? std::min(sum, with) : sum; total + least > limit) return least;
            if (g.rows != ~0ull && (starts[j] >> row & 1u)) {
                const float *m = reinterpret_cast<const float*>(now.words_.data() + g.first + row * 4),
                            *was = reinterpret_cast<const float*>(before.words_.data() + h.first + row * 4);
                if (std::all_of(m, m + 12, is_value)) {
                    sum += matrix_distance(m, was, turned, along, [&](u32 k) { return (g.reads[k % 4] >> (row + k / 4) & 1u) != 0; });
                    row += 2;
                    continue;
                }
            }
            float x[4], y[4];
            std::memcpy(x, now.words_.data() + g.first + row * 4, sizeof(x));
            std::memcpy(y, before.words_.data() + h.first + row * 4, sizeof(y));
            if (row / kBoneRows < h.steps.size()) {  // It goes on
                if (const auto& step = h.steps[row / kBoneRows]; !step.jump) y[3] += step.moved[row % kBoneRows];
            }
            for (u32 k = 0; k < 4; ++k) {
                if (!(g.reads[k] >> std::min(row, 63u) & 1u) || !is_value(x[k]) || !is_value(y[k])) continue;
                const float d = std::abs(x[k] - y[k]);
                sum += g.rows == ~0ull ? d : no_place(d);
                if (can_go_along) with += std::abs(x[k] - y[k] - (k == 3 ? along[row % kBoneRows] : 0.0f));
            }
        }
        parts[j] = {i, can_go_along ? std::min(sum, with) : sum};
        return parts[j].distance;
    };
    const auto distance = [&](const Draw& a, const Draw& b, float limit) {
        float total = 0;
        for (u32 s = 0; s < 2; ++s) {
            for (u32 bank = 0; bank < kBanks; ++bank) {
                total += group_distance(a.bound.bank[s][bank], b.bound.bank[s][bank], total, limit);
                if (total > limit) return total;
            }
        }
        return total;
    };

    // When all moves, each thing is looked for among all that look like it. Most are ruled out by some of their values alone, in
    // which they are not all the same: one of their matrices, or all that is in the groups without any. `distance` never gives
    // less than that.
    struct Value { u32 stage, bank, at; };
    struct Shared { u32 stage, bank; std::vector<u32> groups, which; };  // Few groups for many draws, and which one each has
    struct Alike {
        std::vector<u32> draws;
        usize next = 0;  // After the last one found: the order changes little
        bool known = false, list = false, matrix = false;
        std::vector<Value> values;
        SideBySide side;
        std::vector<Shared> shared;
    };
    // Those of a draw of one of the two pictures, or nothing if one of them is not there
    const auto values_of = [](const PictureValues& p, const Draw& d, const Alike& alike, const auto& fits) {
        std::vector<float> out;
        for (const Value& v : alike.values) {
            const u32 i = d.bound.bank[v.stage][v.bank];
            if (i == kNone || p.groups_[i].words <= v.at || !fits(i, v)) return std::vector<float>();
            out.push_back(reinterpret_cast<const float*>(p.words_.data() + p.groups_[i].first)[v.at]);
        }
        return std::ranges::all_of(out, is_value) ? out : std::vector<float>();
    };
    const auto values_before = [&](const Alike& alike, usize k) {
        return values_of(before, before.draws_[alike.draws[k]], alike, [&](u32 j, const Value&) {
            return alike.list || (alike.matrix ? (starts[j] >> (alike.values[0].at / 4) & 1u) != 0 : starts[j] == 0);
        });
    };
    const auto is_same_group = [&](u32 i, u32 j) {
        if (i == j || i == kNone || j == kNone) return i == j;
        const Group &g = before.groups_[i], &h = before.groups_[j];
        if (g.words != h.words || g.rows != h.rows || g.rows == ~0ull) return false;
        const u32 *x = before.words_.data() + g.first, *y = before.words_.data() + h.first;
        for (u32 row = 0; row < std::min(g.words / 4, 64u); ++row) {  // The others can be anything
            if ((g.rows >> row & 1u) && std::memcmp(x + row * 4, y + row * 4, 16) != 0) return false;
        }
        return true;
    };
    const auto choose_values = [&](Alike& alike) {
        const usize n = alike.draws.size();
        const auto& first = before.draws_[alike.draws[0]].bound.bank;
        std::vector<Value> others;
        for (u32 s = 0; s < 2; ++s) {
            for (u32 bank = 0; bank < kBanks; ++bank) {
                Shared shared{s, bank, {first[s][bank]}, {}};
                for (usize k = 0; k < n && shared.groups.size() <= n / 4 + 1; ++k) {
                    const u32 j = before.draws_[alike.draws[k]].bound.bank[s][bank];
                    if (shared.which.empty()) shared.which.resize(n);
                    u32& which = shared.which[k];
                    which = k == 0 ? 0 : shared.which[k - 1];
                    if (is_same_group(shared.groups[which], j)) continue;
                    which = static_cast<u32>(std::ranges::find(shared.groups, j) - shared.groups.begin());
                    if (which == shared.groups.size()) shared.groups.push_back(j);
                }
                const u32 j = first[s][bank];
                if (shared.groups.size() <= n / 4 + 1) {
                    if (shared.groups.size() > 1 || j != kNone) alike.shared.push_back(std::move(shared));
                    continue;
                }
                if (j == kNone || alike.matrix) continue;
                const Group& h = before.groups_[j];
                alike.list = h.rows == ~0ull;
                const u32 rows = std::min(h.words / 4, 64u);
                for (u32 row = 0; row + 3 <= (alike.list ? std::min(rows, 3u) : rows) && !alike.matrix; ++row) {
                    if (!alike.list && !(starts[j] >> row & 1u)) continue;
                    alike.values.clear();
                    for (u32 v = 0; v < 12; ++v) alike.values.push_back({s, bank, row * 4 + v});
                    alike.matrix = true;
                    const std::vector<float> one = values_before(alike, 0);
                    alike.matrix = !one.empty() && (values_before(alike, 1) != one || values_before(alike, n / 2) != one || values_before(alike, n - 1) != one);
                }
                for (u32 v = 0; !alike.list && starts[j] == 0 && v < rows * 4; ++v) {
                    if (h.reads[v % 4] >> (v / 4) & 1u) others.push_back({s, bank, v});
                }
            }
        }
        if (alike.matrix) return;
        alike.list = false;
        alike.values = std::move(others);
    };
    const auto set_side_by_side = [&](Alike& alike) {
        choose_values(alike);
        alike.known = true;
        alike.side = SideBySide(alike.draws.size(), alike.values.size());
        for (usize k = 0; k < alike.draws.size() && !alike.values.empty(); ++k) {
            std::vector<float> was = values_before(alike, k);
            if (was.empty()) continue;
            if (alike.list) {
                const auto& steps = before.groups_[before.draws_[alike.draws[k]].bound.bank[alike.values[0].stage][alike.values[0].bank]].steps;
                for (u32 r = 0; r < 3 && !steps.empty() && !steps[0].jump; ++r) was[r * 4 + 3] += steps[0].moved[r];
                if (!std::ranges::all_of(was, is_value)) continue;
            }
            std::vector<float> seen = was;
            for (u32 v = 0; v < 12 && alike.matrix && !alike.list && turned; ++v) {
                const float* t = turned->data() + v / 4 * 4;
                seen[v] = t[0] * was[v % 4] + t[1] * was[4 + v % 4] + t[2] * was[8 + v % 4] + (v % 4 == 3 ? t[3] : 0.0f);
            }
            alike.side.set(k, was, seen);
        }
    };
    // How far a draw of now is at least from each of them, or false if that is not known
    const auto least_distances = [&](const Draw& d, const Alike& alike, std::vector<float>& out) {
        const std::vector<float> is = values_of(now, d, alike, [&](u32 i, const Value& v) {
            const Group& g = now.groups_[i];
            return (g.rows == ~0ull) == alike.list && (g.reads[v.at % 4] >> (v.at / 4) & 1u) != 0;
        });
        if (is.empty() && !(alike.values.empty() && !alike.shared.empty())) return false;
        if (alike.matrix) alike.side.matrix_distances(is, along, out);
        else alike.side.other_distances(is, out);
        float all = 0;
        for (const Shared& shared : alike.shared) {
            const u32 i = d.bound.bank[shared.stage][shared.bank];
            std::vector<float> far(shared.groups.size());
            for (usize n = 0; n < far.size(); ++n) {
                const u32 j = shared.groups[n];
                if (i != kNone && j != kNone && (now.groups_[i].rows & ~before.groups_[j].rows) != 0) return false;
                far[n] = group_distance(i, j, 0, std::numeric_limits<float>::infinity());
            }
            if (far.size() == 1) all += far[0];
            else for (usize k = 0; k < out.size(); ++k) out[k] += far[shared.which[k]];
        }
        constexpr float kSure = 0.9999f;  // They are not added up in the same order as in `distance`
        for (float& v : out) v = (v + all) * kSure;
        return true;
    };

    // Of things that look the same, each one gets the nearest: when one comes into view or leaves it, the others stay where they
    // are, and the new one does not come from the place of another.
    std::vector<u32> from(now.draws_.size(), kNone), taken(before.draws_.size(), kNone);
    std::vector<float> far(before.draws_.size(), std::numeric_limits<float>::infinity());  // From what they were taken by
    std::vector<usize> looked(now.draws_.size());  // Among how many
    std::vector<float> at_least;
    // It is nearer to what it is of
    const auto is_of_another = [&](u32 j, float least) { return least >= far[j]; };
    // What the nearest one is not further than, or for something flat, the next one. It looks at those that are likely to be it.
    // Nothing if it is sure that none will do: all are of others, or one of those is much nearer.
    struct Looked { usize at; float distance; };
    std::vector<Looked> likely;
    const auto most_distance = [&](const Draw& d, const std::vector<u32>& alike, bool flat) -> std::optional<float> {
        constexpr float kAny = std::numeric_limits<float>::infinity();
        const usize none = alike.size();
        const auto look_at = [&](usize k) {
            likely.push_back({k, distance(d, before.draws_[alike[k]], kAny)});
            return likely.back().distance;
        };
        float least = kAny, second = kAny;
        usize other = none;  // The nearest of those that are of others
        const auto is_much_nearer = [&](float than) {
            if (other == none || than <= 2.0f * at_least[other]) return false;
            const auto known = std::ranges::find(likely, other, &Looked::at);
            return than > 2.0f * (known != likely.end() ? known->distance : look_at(other));
        };
        for (u32 n = 0; n < 8; ++n) {
            usize nearest = none;
            float low = flat ? second : least;
            for (usize k = 0; k < none; ++k) {
                if (!flat && is_of_another(alike[k], at_least[k])) {
                    if (n == 0 && (other == none || at_least[k] < at_least[other])) other = k;
                } else if (at_least[k] < low && std::ranges::none_of(likely, [&](const Looked& l) { return l.at == k; })) {
                    nearest = k;
                    low = at_least[k];
                }
            }
            // All that are left are further than `least`, or this one is the nearest of them
            if ((nearest == none && !flat && least == kAny) || is_much_nearer(nearest == none ? least : low)) return std::nullopt;
            if (nearest == none) break;
            const float to = look_at(nearest);
            if (!flat && is_of_another(alike[nearest], to)) continue;
            if (to < least) second = std::exchange(least, to);
            else if (to > least) second = std::min(second, to);  // The same one can be drawn twice
        }
        return flat ? second : least;
    };
    for (const bool any_mesh : {false, true}) {  // Some things are in another place of the memory in each picture
        const auto key = [&](const Draw& d) { return any_mesh ? d.kind : d.kind ^ std::rotl(d.mesh * 0x9E3779B97F4A7C15ull, 31); };
        std::unordered_map<u64, Alike> by_key;
        for (u32 j = 0; j < before.draws_.size(); ++j) {
            by_key[key(before.draws_[j])].draws.push_back(j);
            if (any_mesh && taken[j] != kNone) far[j] = 0;  // Those of the same mesh stay together
        }
        std::vector<u32> left;
        for (u32 i = 0; i < now.draws_.size(); ++i) {
            if (from[i] == kNone) left.push_back(i);
        }
        for (usize n = 0; n < left.size(); ++n) {  // It grows when one gives its place to another that is nearer
            const u32 i = left[n];
            const auto it = by_key.find(key(now.draws_[i]));
            if (it == by_key.end()) continue;
            const bool flat = now.draws_[i].flat;
            float least = std::numeric_limits<float>::infinity(), second = least;
            u32 best = kNone;
            const std::vector<u32>& alike = it->second.draws;
            if (flat && any_mesh && looked[i] == alike.size()) continue;  // They are the same ones, and it was like none
            looked[i] = alike.size();
            const usize first = flat ? 0 : it->second.next;
            usize found = 0;
            // The nearest one is not further than `most`, and for something flat, the next one
            bool ruled = false;
            float most = std::numeric_limits<float>::infinity();
            for (usize k = 0; k < alike.size() && (flat || least > 0.0f || taken[best] != kNone); ++k) {
                const usize at = first + k < alike.size() ? first + k : first + k - alike.size();
                const u32 j = alike[at];
                // It was not one of the first, as when all is still. Among a few it is faster to look at them all.
                if (alike.size() >= 16 && k == (it->second.known ? 0u : 2u)) {
                    if (!it->second.known) set_side_by_side(it->second);
                    likely.clear();
                    ruled = least_distances(now.draws_[i], it->second, at_least);
                    if (ruled) {
                        const std::optional<float> can_be = most_distance(now.draws_[i], alike, flat);
                        if (!can_be) {
                            best = kNone;
                            break;
                        }
                        most = *can_be;
                    }
                }
                const float limit = std::min(most, flat ? second : least);
                if (ruled && at_least[at] > limit) continue;
                if (ruled && !flat && 2.0f * at_least[at] > most && is_of_another(j, at_least[at])) continue;  // And not much nearer
                const auto known = ruled ? std::ranges::find(likely, at, &Looked::at) : likely.end();
                const float d = known != likely.end() ? known->distance : distance(now.draws_[i], before.draws_[j], limit);
                if (d > most) continue;
                // The same thing can be drawn twice, with nothing to tell one from the other
                const bool same = d == least && best != kNone && same_values(before.draws_[j], before.draws_[best]), free = taken[j] == kNone;
                if (!flat && is_of_another(j, d)) {
                    second = std::min(second, d);  // It is of another
                } else if (d < least || (same && free && taken[best] != kNone)) {
                    if (flat && !same) second = least;
                    least = d;
                    best = j;
                    found = at;
                } else if (flat && !same) {
                    second = std::min(second, d);
                }
            }
            // One that has just appeared is about as far from all the others, or near one that was already there
            if (best == kNone || (flat && taken[best] != kNone)) continue;
            if (least > 0.0f && (flat ? least > 0.5f * second : least > 2.0f * second)) continue;
            if (taken[best] != kNone) {
                from[taken[best]] = kNone;
                left.push_back(taken[best]);
            }
            it->second.next = found + 1;
            from[i] = best;
            taken[best] = i;
            far[best] = least;
        }
    }

    // Several draws can share the same values, which come from those that most of them had
    std::unordered_map<u64, u32> votes;
    std::vector<u32> most(now.groups_.size()), source(now.groups_.size(), kNone);
    for (u32 i = 0; i < now.draws_.size(); ++i) {
        if (from[i] == kNone) continue;
        for (u32 s = 0; s < 2; ++s) {
            for (u32 bank = 0; bank < kBanks; ++bank) {
                const u32 g = now.draws_[i].bound.bank[s][bank], h = before.draws_[from[i]].bound.bank[s][bank];
                if (g == kNone || h == kNone) continue;
                if (const u32 n = ++votes[u64{g} << 32 | h]; n > most[g]) {
                    most[g] = n;
                    source[g] = h;
                }
            }
        }
    }

    // In a flight, whether most of what is seen goes with the camera, like a rock on which all stand while it falls, or is passed
    // by. And which matrices go with bones, or with what those have: the others are of effects.
    bool all_along = false;
    std::vector<u8> of_scene(in_flight ? now.groups_.size() : 0);
    if (in_flight) {
        std::vector<u8> bones(now.groups_.size());
        u32 go = 0, stay = 0;
        for (u32 i = 0; i < now.groups_.size(); ++i) {
            const Group& g = now.groups_[i];
            const float* m = reinterpret_cast<const float*>(now.words_.data() + g.first);
            bones[i] = g.rows == ~0ull && has_bones(m, g.words / 4);
            if (!bones[i] || source[i] == kNone || before.groups_[source[i]].words != g.words) continue;
            const float* was = reinterpret_cast<const float*>(before.words_.data() + before.groups_[source[i]].first);
            const float moved[3] = {m[3] - was[3], m[7] - was[7], m[11] - was[11]};
            const float off[3] = {moved[0] - along[0], moved[1] - along[1], moved[2] - along[2]};
            if (dot3(off, off) < 0.25f * flight * flight) ++go;
            else if (dot3(moved, moved) < 0.25f * flight * flight) ++stay;
        }
        all_along = go > stay;
        for (const std::vector<u8>* with : {&std::as_const(bones), &std::as_const(of_scene)}) {
            for (const Draw& d : now.draws_) {
                const auto& bank = d.bound.bank[0];
                if (std::ranges::none_of(bank, [&](u32 g) { return g != kNone && (*with)[g]; })) continue;
                for (const u32 g : bank) {
                    if (g != kNone) of_scene[g] = 1;
                }
            }
        }
    }

    for (u32 i = 0; i < now.groups_.size(); ++i) {
        const Group& g = now.groups_[i];
        if (g.stay) continue;
        const Group* h = source[i] == kNone ? nullptr : &before.groups_[source[i]];
        if (h && g.words != h->words) h = nullptr;
        const u32* x = now.words_.data() + g.first;
        const u32 rows = g.words / 4;
        if (!h && !(all_along && g.rows == ~0ull)) continue;
        const bool list = g.rows == ~0ull && has_bones(reinterpret_cast<const float*>(x), rows);
        if (!h && !list) continue;
        const u32* y = h ? before.words_.data() + h->first : x;
        if (h && list) g.steps.resize(rows / kBoneRows);
        if (h && std::memcmp(x, y, g.words * 4ull) == 0) continue;
        const usize at = end_.size();
        end_.resize(at + g.words);
        change_.resize(at + g.words);
        float *a = end_.data() + at, *change = change_.data() + at;
        std::vector<float> b(g.words);
        std::memcpy(a, x, g.words * 4ull);
        std::memcpy(b.data(), y, g.words * 4ull);

        // Only a matrix has something between, and what the camera sees from another side. The number of a drawing of an effect or
        // a lamp that goes on do not.
        bool moves = false;
        const auto move = [&](u32 row, u32 n) {
            for (u32 k = row * 4; k < (row + n) * 4; ++k) {
                change[k] = a[k] - b[k];
                moves |= change[k] != 0.0f;
            }
        };
        // What has nothing between would be left far behind or ahead in the pictures between, when all goes with the camera. It
        // stays where it is on the screen: the bones are places in the world, and these go along.
        const auto go_along = [&](u32 row) {
            for (u32 r = 0; r < kBoneRows; ++r) change[(row + r) * 4 + 3] = along[r];
            moves = true;
        };
        // Whether a matrix takes what has its place in the world to what the camera sees, or saw in the step before. `way` is
        // from where to where the camera went in it.
        const auto is_from_world = [&](u32 row, u32 n, float* way) {
            const float *p = a + row * 4, *q = &b[row * 4];
            const u32 last = n == 4 && dot3(p + 12, p + 12) > 0.0f ? 12 : 8;
            float is[3], was[3];
            if (!zero_point(p, p + 4, p + last, is) || !zero_point(q, q + 4, q + last, was)) return false;
            for (u32 k = 0; k < 3; ++k) way[k] = is[k] - was[k];
            const auto is_way_of = [&](const std::array<float, 3>& camera) {
                const float off[3] = {way[0] - camera[0], way[1] - camera[1], way[2] - camera[2]};
                return dot3(off, off) < 0.01f * dot3(camera.data(), camera.data());
            };
            return is_way_of(now.camera_moved_) || is_way_of(before.camera_moved_);
        };
        // It has the turn of the camera and its place, and halfway between two of them the camera is not halfway between both
        // places: it is off by the turn times the way. On foot that is nothing, and in a flight it is centimetres.
        const auto bend = [&](u32 row, u32 n, const float* way) {
            const float *p = a + row * 4, *q = &b[row * 4];
            for (u32 r = 0; r < n; ++r) {
                const float turn[3] = {p[r * 4] - q[r * 4], p[r * 4 + 1] - q[r * 4 + 1], p[r * 4 + 2] - q[r * 4 + 2]};
                bends_.push_back({at + (row + r) * 4 + 3, dot3(turn, way)});
            }
        };
        const auto is_bone = [](const float* m) { return std::all_of(m, m + kBoneRows * 4, is_value); };
        if (!h) {
            for (u32 row = 0; row + kBoneRows <= rows; row += kBoneRows) {
                if (matrix_rows(a + row * 4, kBoneRows) != 0) go_along(row);
            }
        } else if (list) {
            const bool known = h->steps.size() == g.steps.size();
            const u32 sure = sure_rows(rows) / kBoneRows;
            u32 seen = 0, jumps = 0;
            for (u32 i = 0; i < g.steps.size(); ++i) {
                const float *p = a + i * kBoneRows * 4, *q = &b[i * kBoneRows * 4];
                if (matrix_rows(p, kBoneRows) == 0 || matrix_rows(q, kBoneRows) == 0) continue;
                auto& step = g.steps[i];
                step.moved = {p[3] - q[3], p[7] - q[7], p[11] - q[11]};
                if (known) step.jump = is_jump(step.moved, h->steps[i].moved);
                if (i < sure) ++seen, jumps += step.jump;
            }
            for (auto& step : g.steps) step.jump = seen != 0 && jumps == seen;  // All the bones jump, or none
            for (u32 i = 0; i < g.steps.size(); ++i) {
                const float *p = a + i * kBoneRows * 4, *q = &b[i * kBoneRows * 4];
                if (!g.steps[i].jump && is_bone(p) && is_bone(q) && is_movement(p, q, kBoneRows, flight, true)) move(i * kBoneRows, kBoneRows);
                else if (all_along && matrix_rows(p, kBoneRows) != 0) go_along(i * kBoneRows);
            }
        } else if (along && g.rows == ~0ull) {  // Something flat, like a mark on the ground, does not look like bones
            for (u32 row = 0; row + kBoneRows <= rows; row += kBoneRows) {
                const float *p = a + row * 4, *q = &b[row * 4];
                if (!is_bone(p) || !is_bone(q)) continue;
                const float off[3] = {p[3] - q[3] - along[0], p[7] - q[7] - along[1], p[11] - q[11] - along[2]};
                if (dot3(off, off) < 0.25f * flight * flight) move(row, kBoneRows);
            }
        }
        for (u32 row = 0; h && !list && row < rows;) {
            const float *p = a + row * 4, *q = &b[row * 4];
            const u32 read = rows_read(g.rows, row, rows);
            const u32 n = starts_later(p, read) || starts_later(q, read) ? 0 : matrix_rows(p, std::min(read, 4u));
            const u32 all = std::max(n, 1u);
            if (n != 0 && matrix_rows(q, std::min(read, 4u)) == n) {
                if (is_movement(p, q, n, flight) && (!g.flat || is_same_flat(p, q, n))) {
                    float way[3];
                    const bool from_world = along && is_from_world(row, n, way);
                    // The points of a flame or a trail are in the world, and only those of now are known. When all goes with the
                    // camera so do they, and what stays is where they are seen.
                    if (from_world && all_along && !of_scene[i]) {
                        row += all;
                        continue;
                    }
                    move(row, n);
                    if (from_world) bend(row, n, way);
                }
            } else {
                for (u32 r = 0; r < std::min(read, all); ++r) {
                    if (p[r * 4 + 3] == q[r * 4 + 3] && goes_with_camera(p + r * 4, q + r * 4, turned)) move(row + r, 1);
                }
            }
            row += all;
        }
        if (moves) {
            blocks_.push_back({g.place, g.before, at * sizeof(float), g.words * sizeof(float)});
        } else {
            end_.resize(at);
            change_.resize(at);
            while (!bends_.empty() && bends_.back().first >= at) bends_.pop_back();
        }
    }
    // The first picture of a scene comes with where all was in the scene before, for the blur, and nothing goes from there to
    // what the second one has. The first step of a flight looked like a cut, and it was none if the next one goes on like it.
    same_scene_ = !before.after_cut_ || in_flight;
    if (!same_scene_) blocks_.clear();
    return !blocks_.empty();
}

void PictureMotion::write(float moment, u8* out) const {
    const float back = moment - 1.0f;
    const usize n = end_.size();
    const float *end = end_.data(), *change = change_.data();
    float* to = reinterpret_cast<float*>(out);
    for (usize i = 0; i < n; ++i) {
        const float moved = end[i] + change[i] * back;
        to[i] = change[i] == 0.0f ? end[i] : moved;  // Not a sum with 0: it can be anything
    }
    for (const auto& [i, by] : bends_) {
        if (moment != 1.0f) to[i] = end[i] + (change[i] - moment * by) * back;  // `out` is slow to read
    }
}

}  // namespace b2::gfx
