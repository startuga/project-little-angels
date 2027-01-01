#include "menu/chapters.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <utility>

namespace b2::menu {

namespace {

struct Start {
    std::string_view name;
    u32 first;      // The lowest number of its phases
    u32 start = first;  // The phase where it starts
};
constexpr Start kChapters[] = {
    {"Opening", 0x110},      {"Prologue", 0x115, 0x120}, {"Chapter I", 0x212},   {"Chapter II", 0x230},    {"Chapter III", 0x240}, {"Chapter IV", 0x24b},
    {"Chapter V", 0x262},    {"Chapter VI", 0x280},      {"Chapter VII", 0x340}, {"Chapter VIII", 0x430},  {"Chapter IX", 0x450},  {"Chapter X", 0x510},
    {"Chapter XI", 0x560},   {"Chapter XII", 0x580},     {"Chapter XIII", 0x620}, {"Chapter XIV", 0x640},  {"Chapter XV", 0x670},  {"Chapter XVI", 0x710},
};

// The names that say little word by word
constexpr std::pair<std::string_view, std::string_view> kNames[] = {
    {"START", "Start of the area"},
    {"FREE", "Start of the area"},
    {"START_EV_END", "After the first scene"},
    {"START_POLE_END", "After the first pole"},
    {"IN", "Way in"},
    {"RETURN", "Way back"},
    {"R202_DEL", "Further on"},
    {"R604_DEL", "Further on"},
    {"MOVE_END", "End of the path"},
    {"GET_BLUE_EV", "The new guns, scene"},
    {"BATTLE_A_HAS_BLUE", "Battle A, with the new guns"},
    {"RYU_BOSS_IN_EV", "The dragon arrives"},
    {"TRAIN_JUMP", "Jump to the train"},
    {"TUTO_SELECT", "Practice, choice"},
    {"TUTO_BURST_SELECT", "Practice, choice 2"},
    {"TUTO_PUNCH", "Practice, punches"},
    {"TUTO_TP_MOVE", "Practice, moves"},
    {"CATCH_UP_EV", "Catching up, scene"},
    {"VRS_10_MUCHI_B", "Verse 10"},
    {"BTL_OUT_BUILDING", "Battle outside the building"},
    {"BTL_TOP_BUILDING", "Battle on top of the building"},
    {"BOY_MEETS", "Meeting the boy"},
    {"GIMMICK_ON", "The mechanism moves"},
    {"GARDEN_AFTER", "After the garden"},
    {"SUICHU", "Under the water"},
    {"WAGIRI_SAVE", "Round slices, later"},
    {"WAGIRI_WALK_NEW", "Walk over the slices"},
    {"WAGIRI_WALK2", "Walk over the slices 2"},
    {"TOWER_DAWN", "The tower falls"},
    {"GRAVE_OUT", "Out of the grave"},
    {"ROLL_START", "Rolling"},
    {"TEKKYU_BATTLE", "Battle with the iron ball"},
    {"MANTA_FINISH", "End of the manta"},
    {"GATE_NO_KEY", "Gate, without the key"},
    {"GATE_GET_KEY_EV", "Gate, with the key"},
    {"GET_KEY", "The key"},
    {"GUARDIAN_MAE", "Before the guardian"},
    {"MAJU", "Demon tree"},
    {"MAJU_END", "After the demon tree"},
    {"BTL_IN", "Battle inside"},
    {"LENGTHEN_IVY", "The ivy grows"},
    {"ACROSS_IVY", "Over the ivy"},
    {"TO_COLISEUM", "Path to the coliseum"},
    {"TO_COLISEUM_2", "Path to the coliseum 2"},
    {"RODAN_ON_MANTA", "On the manta"},
    {"LADY_BOSS1", "Boss 1"},
    {"LADY_BOSS2", "Boss 2"},
    {"FOREST2_2", "Forest 2, later"},
    {"PLAZA_IN", "Into the plaza"},
    {"BATTLE_BOSS_IN_EV", "The boss arrives"},
    {"BATTLE_BOSS", "Boss"},
    {"BATTLE_BOSS_END", "After the boss"},
    {"BATTLE_SHIP_EV_END", "After the ship"},
    {"STAIR", "Stairs"},
    {"BTL_WATERFALL_END", "After the waterfall battle"},
    {"BTL_WATERFALL_AFTER_END", "Past the waterfall"},
    {"WITCH_END", "After the witches"},
    {"G_WALL_END", "After the wall"},
    {"BELOVED_HAND_END", "After the giant hand"},
    {"BELOVED_BRIDGE_END", "After the giant on the bridge"},
    {"BTL_LAVA_END", "After the lava battle"},
    {"EV_BOSS_START", "Boss, scene"},
    {"EVENT_BOSS_START", "Boss, scene"},
    {"WAR_GROUND_ON", "War on the ground"},
    {"WAR_GROUND_HILL", "War on the hill"},
    {"WAR_GROUND_BRIDGE", "War on the bridge"},
    {"WAR_GROUND_BRIDGE_END", "After the bridge"},
    {"WAR_GROUND_BOSS", "Boss on the ground"},
    {"WAR_SKY", "War in the sky"},
    {"FALL_BTL", "Battle while falling"},
    {"PART_03_BOSS_B", "Part 3 boss, later"},
    {"BOSS_1ST", "Boss, first part"},
    {"BOSS_2ND_GROUND", "Boss, second part on the ground"},
    {"BOSS_2ND_SKY", "Boss, second part in the sky"},
    {"BOSS_3RD", "Boss, third part"},
    {"EVENT_DOUBLE_INVOCATION", "Two summons, scene"},
    {"LAST_SHOOTING", "Last shot"},
};

constexpr std::pair<std::string_view, std::string_view> kWords[] = {
    {"BTL", "battle"}, {"EV", "scene"}, {"EVENT", "scene"}, {"SAVE", "checkpoint"}, {"VRS", "verse"}, {"WAGIRI", "round slices"}, {"MOVE", "path"},
};

bool is_number(std::string_view word) {
    return !word.empty() && std::ranges::all_of(word, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
}

// "BTL01" gives "BTL" and "01"
std::vector<std::string_view> words_of(std::string_view text) {
    std::vector<std::string_view> out;
    while (!text.empty()) {
        const usize end = std::min(text.find('_'), text.size());
        const std::string_view word = text.substr(0, end);
        text.remove_prefix(std::min(end + 1, text.size()));
        usize letters = word.size();
        while (letters > 0 && is_number(word.substr(letters - 1, 1))) --letters;
        if (letters > 0) out.push_back(word.substr(0, letters));
        if (letters < word.size()) out.push_back(word.substr(letters));
    }
    return out;
}

std::string phrase(const std::vector<std::string_view>& words) {
    std::string out;
    for (std::string_view word : words) {
        if (!out.empty()) out += ' ';
        if (is_number(word)) {
            word.remove_prefix(std::min(word.find_first_not_of('0'), word.size() - 1));
            out += word;
            continue;
        }
        if (word.size() == 1) {  // Battle A, battle B
            out += word;
            continue;
        }
        const auto known = std::ranges::find(kWords, word, &std::pair<std::string_view, std::string_view>::first);
        if (known != std::end(kWords)) out += known->second;
        else std::ranges::transform(word, std::back_inserter(out), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
    }
    return out;
}

}  // namespace

std::string name_of_point(std::string_view text) {
    // The number of the phase goes first in most of them
    if (text.size() > 5 && text[0] == 'P' && text[4] == '_' && std::isxdigit(static_cast<unsigned char>(text[1]))) text.remove_prefix(5);
    for (const auto& [from, to] : kNames) {
        if (from == text) return std::string(to);
    }
    std::vector<std::string_view> words = words_of(text);
    const auto take_last = [&](std::string_view word) {
        if (words.size() < 2 || words.back() != word) return false;
        words.pop_back();
        return true;
    };
    std::string out;
    if (take_last("END")) {
        const bool scene = take_last("EV") || take_last("EVENT");
        const std::string what = phrase(words) + (scene ? " scene" : "");
        out = (is_number(words.back()) && !scene ? "After " : "After the ") + what;
    } else if (take_last("EV") || take_last("EVENT")) {
        out = phrase(words) + ", scene";
    } else {
        if (!take_last("SAVE")) take_last("START");
        out = words.size() == 1 && is_number(words[0]) ? "Part " + phrase(words) : phrase(words);
    }
    if (!out.empty()) out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

std::vector<Chapter> chapters_of(const std::vector<rt::Place>& places) {
    std::vector<Chapter> out;
    for (usize i = 0; i < std::size(kChapters); ++i) {
        const Start& start = kChapters[i];
        const u32 next = i + 1 < std::size(kChapters) ? kChapters[i + 1].first : ~0u;
        Chapter chapter{.name = start.name, .points = {}};
        for (const rt::Place& p : places) {
            if (p.phase >= start.first && p.phase < next) chapter.points.push_back({.place = p, .name = name_of_point(p.text)});
        }
        if (chapter.points.empty()) continue;
        std::ranges::stable_partition(chapter.points, [&](const Point& p) { return p.place.phase == start.start; });
        if (chapter.points.front().place.phase == start.start) chapter.points.front().name = "Start of the chapter";
        int area = 0;
        for (usize j = 0; j < chapter.points.size(); ++j) {
            area += j == 0 || chapter.points[j].place.phase != chapter.points[j - 1].place.phase;
            chapter.points[j].area = area;
        }
        if (area == 1) {
            for (Point& p : chapter.points) p.area = 0;
        }
        out.push_back(std::move(chapter));
    }
    return out;
}

}  // namespace b2::menu
