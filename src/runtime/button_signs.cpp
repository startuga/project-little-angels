#include "runtime/button_signs.hpp"

#include "runtime/dispatch.hpp"
#include "runtime/game_options.hpp"
#include "runtime/memory.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace b2::rt {

namespace {

// The game has a number for each name of a picture and of a cut: the CRC-32 of the name in small letters, without its highest bit
constexpr u32 number_of_name(std::string_view name) {
    u32 crc = ~0u;
    for (const char c : name) {
        crc ^= static_cast<u8>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        for (int bit = 0; bit < 8; ++bit) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320 : 0);
    }
    return ~crc & 0x7fffffff;
}
constexpr u32 kPicture = number_of_name("core_sys_btn");  // The one with the buttons
// Its cuts, in the order of ButtonSign
constexpr u32 kFirstNew = static_cast<u32>(ButtonSign::FightB);
constexpr auto kCuts = [] {
    constexpr std::string_view kNumbers[] = {"001", "002", "003", "004", "005", "006", "007", "008", "009", "010", "011", "012", "013",
                                             "014", "015", "016", "017", "018", "019", "020", "021", "023", "024", "027", "028"};
    static_assert(std::size(kNumbers) == kFirstNew);
    std::array<u32, kFirstNew> cuts{};
    for (u32 i = 0; i < kFirstNew; ++i) {
        char name[] = "btn_000";
        std::ranges::copy(kNumbers[i], name + 4);
        cuts[i] = number_of_name({name, 7});
    }
    return cuts;
}();
constexpr u32 number(ButtonSign s) { return static_cast<u32>(s); }

// Buttons that the game has in other pictures: the large ones of a few prompts in the middle of a fight, the stick in the help of
// the jet and the horse, and what turns the pages of the book. Each one has the width that it has on the screen.
constexpr struct { std::string_view picture, cut; ButtonSign sign; float width; } kInOtherPictures[] = {
    {"hud1_main", "hud1_actbutton_ZR", ButtonSign::ZR, 50}, {"hud1_main", "hud1_actbutton_R", ButtonSign::R, 78},
    {"hud1_main", "hud1_actbutton_L", ButtonSign::L, 78},   {"hud1_main", "hud1_actbutton_ZL", ButtonSign::ZL, 50},
    {"tutorial_btn", "btn_029", ButtonSign::LeftStickUp, 38}, {"tutorial_btn", "btn_030", ButtonSign::LeftStickDown, 38},
    {"sub_main", "sub_parts_01_L", ButtonSign::L, 50},        {"sub_main", "sub_parts_02_R", ButtonSign::R, 50}};
constexpr auto kOtherNumbers = [] {  // Of the picture and the cut of each one
    std::array<std::pair<u32, u32>, std::size(kInOtherPictures)> numbers{};
    for (usize i = 0; i < numbers.size(); ++i) numbers[i] = {number_of_name(kInOtherPictures[i].picture), number_of_name(kInOtherPictures[i].cut)};
    return numbers;
}();
// The cut with the drawing of the controller. The screens that have it explain the fight, and it comes before their buttons.
constexpr u32 kDrawingOfController = number_of_name("pad_01");

static_assert(kPicture == 0x79c096fa && kCuts[0] == 0x0e69c8e4 && kDrawingOfController == 0x438ecd8f && kOtherNumbers[0].second == 0x7e3610ec);

// In the list of cuts
constexpr u64 kCount = 0x4, kEntries = 0x8, kEntrySize = 0x60;
constexpr u64 kCut = 0x40, kOfPicture = 0x44, kPlace = 0x48;  // In an entry. The place is four floats: x, y, width and height.
// In a picture
constexpr u64 kHolder = 0x18, kNumber = 0x64;
constexpr u64 kTexture = 0x8;  // In what holds it, a pointer to the NVNtexture
// In a character: its place in the picture, from 0 to 1, and the picture
constexpr u64 kFrom = 0xc, kTo = 0x14, kCharacterPicture = 0x28;
// In a piece of a screen: the numbers of its picture and its cut, the list where that is, its picture, its place there in pixels, and
// its size on the screen, which is only used when it does not have that of the cut
constexpr u64 kPieceSize = 0x8, kPieceLikeCut = 0x2c;
constexpr u64 kPieceNumbers = 0x48, kPieceCuts = 0x58, kPiecePicture = 0x70, kPiecePlace = 0x78;
constexpr u64 kPieceFound = 0x54, kPieceEnd = 0x90;  // What the game writes when it finds the cut
constexpr u64 kFindCut = 0xbd1e88;  // The function of the game that does it, for a piece

std::mutex g_mutex;
ButtonPicture g_picture;
u64 g_cuts = 0;  // The list that g_picture is from
std::atomic<bool> g_new_signs_drawn = false;

// A piece that shows a button, to find its cut again
struct Piece {
    std::array<u32, 2> wanted{};  // The numbers of its picture and its cut
    std::array<u32, (kPieceEnd - kPieceFound) / 4> found{};
    std::array<u32, 2> size{};  // That the game gave it, like the next one
    u8 like_cut = 0;
    bool resized = false;  // It has another one now
    bool of_controls = false;  // See t_controls_screen
};
std::unordered_map<u64, Piece> g_pieces;  // By their place in memory. Some are already gone.
std::atomic<bool> g_pieces_have_new = false;

template <usize N>
std::array<u32, N> words_at(u64 place) {
    std::array<u32, N> words{};
    for (usize i = 0; i < N; ++i) words[i] = mem_read<u32>(place + 4 * i);
    return words;
}
bool is_there(u64 place, const Piece& piece) {
    return words_at<2>(place + kPieceNumbers) == piece.wanted && words_at<std::tuple_size_v<decltype(piece.found)>>(place + kPieceFound) == piece.found;
}
bool shows_new_signs() { return g_game_options.other_buttons && g_new_signs_drawn; }

// The place of the text that the game is about to draw
struct Next {
    u64 character = 0, letter = 0, line = 0;
};
thread_local Next t_next;
thread_local bool t_controls_screen = false;
thread_local u32 t_layouts = 0;  // That the game is making now, one inside another
thread_local std::optional<usize> t_other;  // Which of kInOtherPictures the game is about to find

bool overlap(const SignPlace& a, const SignPlace& b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }

// The words of a text come in pairs: a letter and how far it is from the one before
constexpr u16 kSign = 0x8003, kEndOfLine = 0x8000;
constexpr u32 kLongestLine = 512;

// The guides at the bottom of a menu say what each button does there, one in each line and at its start. The buttons in the
// middle of a sentence are those of a fight, and so are several together.
bool is_guide(u64 line, u64 letter) {
    if (letter != line) return false;
    for (u32 i = 1; i < kLongestLine; ++i) {
        const u16 word = mem_read<u16>(line + 4 * i);
        if (word == kEndOfLine) return true;
        if (word == kSign) return false;
    }
    return false;
}

std::optional<ButtonSign> fight_sign(ButtonSign s) {
    if (s == ButtonSign::B) return ButtonSign::FightB;
    if (s == ButtonSign::A) return ButtonSign::FightA;
    if (s == ButtonSign::X) return ButtonSign::FightX;
    return std::nullopt;
}

// `picture` is one of the game, with a list of its cuts
bool is_button_picture(u64 picture, u64 cuts) {
    if (!(g_game_options.other_buttons || g_game_options.follow_buttons) || picture == 0 || cuts == 0 || mem_read<u32>(picture + kNumber) != kPicture) return false;
    const u64 holder = mem_read<u64>(picture + kHolder), texture = holder != 0 ? mem_read<u64>(holder + kTexture) : 0;
    if (texture == 0) return false;
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_picture.texture == texture && g_cuts == cuts) return true;
    const auto places = places_of_signs(cuts);
    if (!places) return false;
    g_cuts = cuts;
    g_picture = {texture, *places};
    return true;
}

}  // namespace

std::optional<SignPlaces> places_of_signs(u64 list) {
    SignPlaces places{};
    std::vector<SignPlace> taken;
    const u64 entries = list + mem_read<u32>(list + kEntries);
    for (u32 i = 0; i < mem_read<u32>(list + kCount); ++i) {
        const u64 entry = entries + i * kEntrySize;
        if (mem_read<u32>(entry + kOfPicture) != kPicture) continue;
        const auto side = [&](u32 n) { return static_cast<u32>(std::clamp(mem_read<float>(entry + kPlace + 4 * n), 0.0f, float{kButtonPictureSize})); };
        const SignPlace place{side(0), side(1), side(2), side(3)};
        taken.push_back(place);
        const auto cut = std::ranges::find(kCuts, mem_read<u32>(entry + kCut));
        if (cut != kCuts.end()) places[static_cast<usize>(cut - kCuts.begin())] = place;
    }
    for (u32 i = 0; i < kFirstNew; ++i) {
        if (places[i].w == 0 || places[i].h == 0) return std::nullopt;
    }
    constexpr u32 kSideOfTilted = 24;  // There is no room for a larger one in all the languages
    const std::pair<ButtonSign, SignPlace> kNew[] = {{ButtonSign::FightB, places[number(ButtonSign::B)]}, {ButtonSign::FightA, places[number(ButtonSign::A)]},
                                                     {ButtonSign::FightX, places[number(ButtonSign::X)]}, {ButtonSign::LeftStickUp, {0, 0, kSideOfTilted, kSideOfTilted}},
                                                     {ButtonSign::LeftStickDown, {0, 0, kSideOfTilted, kSideOfTilted}}};
    for (auto [sign, free] : kNew) {
        const auto look = [&] {
            for (free.y = 0; free.y + free.h <= kButtonPictureSize; ++free.y) {
                for (free.x = 0; free.x + free.w <= kButtonPictureSize;) {
                    const auto other = std::ranges::find_if(taken, [&](const SignPlace& t) { return overlap(t, free); });
                    if (other == taken.end()) return true;
                    free.x = other->x + other->w;
                }
            }
            return false;
        };
        if (!look()) return std::nullopt;
        taken.push_back(free);
        places[number(sign)] = free;
    }
    return places;
}

ButtonPicture button_picture() {
    std::lock_guard<std::mutex> lk(g_mutex);
    return g_picture;
}

void forget_button_picture(u64 texture) {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_picture.texture == texture) g_picture = {};
}

void set_new_signs_drawn(bool drawn) { g_new_signs_drawn = drawn; }

bool signs_are_old() { return g_game_options.follow_buttons && g_pieces_have_new != shows_new_signs(); }

void find_signs_again() {
    std::unordered_map<u64, Piece> pieces;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        pieces.swap(g_pieces);  // The ones that are still there come back
    }
    g_pieces_have_new = shows_new_signs();
    const bool of_controls = t_controls_screen;
    for (const auto& [place, piece] : pieces) {
        if (!is_there(place, piece)) continue;
        if (piece.resized) {
            for (u64 i = 0; i < 2; ++i) mem_write<u32>(place + kPieceSize + 4 * i, piece.size[i]);
            mem_write<u8>(place + kPieceLikeCut, piece.like_cut);
        }
        t_controls_screen = piece.of_controls;
        CpuContext ctx{};
        ctx.x[0] = place;
        dispatch_indirect(ctx, g_image_base + kFindCut);
    }
    t_controls_screen = of_controls;
}

void place_of_character(u64 character, u64 text, u64 line, u64 letter) {
    if (!g_game_options.other_buttons) return;
    constexpr u64 kWords = 0x8, kFirstWord = 0x14;  // The second one is before the end of `line`
    t_next = {character, letter, mem_read<u64>(text + kWords) + mem_read<u32>(line - kFirstWord)};
}

void sign_of_text(u64 character, u64 cuts, u32 code) {
    if (!is_button_picture(mem_read<u64>(character + kCharacterPicture), cuts) || !shows_new_signs()) return;
    if (t_next.character != character || is_guide(t_next.line, t_next.letter)) return;
    constexpr ButtonSign kCodes[] = {ButtonSign::A, ButtonSign::B, ButtonSign::B, ButtonSign::A, ButtonSign::Y, ButtonSign::X};
    if ((code & 0xffff) >= std::size(kCodes)) return;
    const auto sign = fight_sign(kCodes[code & 0xffff]);
    if (!sign) return;
    const SignPlace p = button_picture().places[number(*sign)];
    const auto part = [](u32 pixels) { return static_cast<float>(pixels) / kButtonPictureSize; };
    mem_write<float>(character + kFrom, part(p.x));
    mem_write<float>(character + kFrom + 4, part(p.y));
    mem_write<float>(character + kTo, part(p.x + p.w));
    mem_write<float>(character + kTo + 4, part(p.y + p.h));
}

void layout_starts() {
    if (t_layouts++ == 0) t_controls_screen = false;
}

void layout_ends() { --t_layouts; }

void cut_of_piece(u64& picture, u64& cut) {
    t_other.reset();
    if (!shows_new_signs()) return;
    const auto other = std::ranges::find(kOtherNumbers, std::pair(static_cast<u32>(picture), static_cast<u32>(cut)));
    if (other == kOtherNumbers.end()) return;
    t_other = static_cast<usize>(other - kOtherNumbers.begin());
    picture = kPicture;
    cut = kCuts[number(ButtonSign::LeftStick)];  // Any of that picture: piece_has_cut puts the right place
}

namespace {

// The new sign for a piece that has just got its cut
void show_new_sign(u64 piece, u32 cut) {
    const auto show = [&](ButtonSign s) {
        const SignPlace p = button_picture().places[number(s)];
        const u32 values[] = {p.x, p.y, p.w, p.h};
        for (u64 i = 0; i < std::size(values); ++i) mem_write<float>(piece + kPiecePlace + 4 * i, static_cast<float>(values[i]));
        return p;
    };
    if (t_other) {
        const auto& other = kInOtherPictures[*t_other];
        const SignPlace p = show(other.sign);
        mem_write<float>(piece + kPieceSize, other.width);
        mem_write<float>(piece + kPieceSize + 4, other.width * static_cast<float>(p.h) / static_cast<float>(p.w));
        mem_write<u8>(piece + kPieceLikeCut, 0);
        return;
    }
    if (!t_controls_screen) return;
    const auto known = std::ranges::find(kCuts, cut);
    if (known == kCuts.end()) return;
    if (const auto sign = fight_sign(static_cast<ButtonSign>(known - kCuts.begin()))) show(*sign);
}

}  // namespace

void piece_has_cut(u64 piece) {
    if (!g_game_options.other_buttons && !g_game_options.follow_buttons) return;
    Piece now{.wanted = words_at<2>(piece + kPieceNumbers), .size = words_at<2>(piece + kPieceSize), .like_cut = mem_read<u8>(piece + kPieceLikeCut), .of_controls = t_controls_screen};
    const auto [picture, cut] = now.wanted;
    if (cut == kDrawingOfController) t_controls_screen = true;
    const bool has_button = is_button_picture(mem_read<u64>(piece + kPiecePicture), mem_read<u64>(piece + kPieceCuts));
    if (has_button && shows_new_signs()) show_new_sign(piece, cut);
    if (!g_game_options.follow_buttons || !(has_button || std::ranges::find(kOtherNumbers, std::pair(picture, cut)) != kOtherNumbers.end())) return;

    std::lock_guard<std::mutex> lk(g_mutex);
    if (const auto before = g_pieces.find(piece); before != g_pieces.end() && before->second.resized && before->second.wanted == now.wanted && now.like_cut == 0) {
        now.size = before->second.size;  // The game looks again, for the same one
        now.like_cut = before->second.like_cut;
    }
    now.resized = t_other.has_value();
    now.found = words_at<std::tuple_size_v<decltype(now.found)>>(piece + kPieceFound);
    constexpr usize kMany = 1024;  // Far more than all the screens have
    if (g_pieces.size() >= kMany) std::erase_if(g_pieces, [](const auto& p) { return !is_there(p.first, p.second); });
    g_pieces.insert_or_assign(piece, now);
}

}  // namespace b2::rt
