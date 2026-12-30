#pragma once

#include "common/types.hpp"

#include <array>
#include <unordered_map>
#include <utility>
#include <vector>

namespace b2::gfx {

// What the shaders read in each draw of a picture of the game. Written down while the picture is made.
class PictureValues {
public:
    static constexpr u32 kNone = ~0u;
    static constexpr u32 kBanks = 17;
    using Reads = std::array<std::array<u64, 4>, kBanks>;  // As CompiledShader::cbuf_reads
    // What the vertex and the fragment shader have in each bank, as given by add_values()
    struct Bound {
        std::array<std::array<u32, kBanks>, 2> bank;
        Bound() { for (auto& stage : bank) stage.fill(kNone); }
    };

    void clear();
    // `place` is where the shaders read them. Those that `stay` are not a movement, whatever they do.
    u32 add_values(u64 place, const u8* data, u32 size, bool stay);
    // Something else than a draw reads these rows of them, one bit for each
    void add_reads(u32 group, u64 rows);
    // Where the shaders also read what they were in the picture that was shown before
    void set_before(u32 group, u64 place) { groups_[group].before = place; }
    // Draws with the same `kind` can be the same thing in two pictures, and almost certainly are with the same `mesh` too. Only
    // a `flat` one, a rectangle of an effect, looks like all the others.
    void add_draw(u64 kind, u64 mesh, bool flat, const Bound& bound, const Reads& vertex, const Reads& fragment);

private:
    friend class PictureMotion;
    struct Group {
        u64 place, before = 0;
        u32 first, words;
        bool stay, flat;
        // Bit R of each: whether the shaders read that value of row R. The others can be anything, and change by themselves.
        std::array<u64, 4> reads;
        u64 rows;  // Whether any value of the row is read
        // Of each bone of a list, in metres since the picture before. PictureMotion writes it down for the next picture.
        struct Step { std::array<float, 3> moved; bool jump; };
        mutable std::vector<Step> steps;
    };
    struct Draw { u64 kind, mesh; bool flat; Bound bound; };
    std::vector<u32> words_;
    std::vector<Group> groups_;
    std::vector<Draw> draws_;
    std::unordered_map<u64, u32> group_at_;
    // Also written down by PictureMotion
    mutable bool after_cut_ = false;
    mutable std::array<float, 3> camera_moved_{};  // In metres since the picture before
};

// Finds each draw of a picture in the picture before, and gives what the shaders read at any moment between the two. The game
// keeps its 60 steps per second: only what is seen gets more of them.
class PictureMotion {
public:
    struct Block { u64 place, before, offset, size; };  // `offset` is in what write() gives, and `before` as in set_before(), or 0

    // False if nothing moves, or if the camera went to another place and there is nothing between both pictures
    bool match(const PictureValues& before, const PictureValues& now);
    bool same_scene() const { return same_scene_; }  // Whether both are of the same scene, also when nothing moves
    const std::vector<Block>& blocks() const { return blocks_; }
    u64 bytes() const { return end_.size() * sizeof(float); }
    void write(float moment, u8* out) const;  // 0 is the picture before and 1 is this one, exactly as the game made it

private:
    bool same_scene_ = false;
    std::vector<Block> blocks_;
    std::vector<float> end_, change_;
    std::vector<std::pair<usize, float>> bends_;  // The values that do not go in a straight line, and by how much
};

}  // namespace b2::gfx
