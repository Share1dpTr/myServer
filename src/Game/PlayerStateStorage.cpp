#include "PlayerStateStorage.h"

#include "../World/Storage/BlockNames.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
constexpr std::string_view StateFormat = "myServer-player-state-v1";
}

PlayerStateStorage::PlayerStateStorage(const std::filesystem::path& a_WorldDirectory) : m_Directory(a_WorldDirectory / "players") {}

std::filesystem::path PlayerStateStorage::PathFor(const PlayerUuid& a_Uuid) const {
    constexpr char Hex[] = "0123456789abcdef";
    std::string    Name;
    Name.reserve(a_Uuid.size() * 2);
    for (const auto Byte : a_Uuid) {
        Name.push_back(Hex[Byte >> 4]);
        Name.push_back(Hex[Byte & 0x0F]);
    }
    return m_Directory / (Name + ".player");
}

std::optional<PlayerStateStorage::State> PlayerStateStorage::Load(const PlayerUuid& a_Uuid) const {
    const auto    Path = PathFor(a_Uuid);
    std::ifstream Input(Path);
    if (!Input && !std::filesystem::exists(Path)) { return std::nullopt; }
    Input.imbue(std::locale::classic());

    const auto  Invalid = [&] { return std::runtime_error("Invalid player save: " + Path.string()); };
    std::string Version;
    State       Saved{};
    auto& [Pose, Hotbar] = Saved;
    if (!(Input >> Version >> Pose.X >> Pose.Y >> Pose.Z >> Pose.Yaw >> Pose.Pitch >> Hotbar.SelectedSlot) || Version != StateFormat ||
        !Pose.HasValidPosition() || !std::isfinite(Pose.Yaw) || !std::isfinite(Pose.Pitch) || Hotbar.SelectedSlot >= Hotbar.Items.size()) {
        throw Invalid();
    }
    for (auto& Item : Hotbar.Items) {
        // 每个槽位写作 数量*方块名，空槽为 0*minecraft:air。
        std::string Token;
        if (!(Input >> Token)) { throw Invalid(); }
        std::string_view Name      = Token;
        std::uint32_t    Count     = 0;
        const auto       Separator = Name.find('*');
        if (Separator == Name.npos) { throw Invalid(); }
        const auto End           = Name.data() + Separator;
        const auto [Next, Error] = std::from_chars(Name.data(), End, Count);
        if (Error != std::errc{} || Next != End || Count > HotbarItem::MaxCount) { throw Invalid(); }
        Name.remove_prefix(Separator + 1);
        const auto Block = std::ranges::find(BlockNames, Name);
        if (Block == BlockNames.end()) { throw Invalid(); }
        const auto Type = static_cast<BlockType>(Block - BlockNames.begin());
        if ((Type == BlockType::Air) != (Count == 0)) { throw Invalid(); }
        Item = {Type, false, Count};
    }
    Input >> std::ws;
    if (!Input.eof() || Input.bad()) { throw Invalid(); }
    return Saved;
}

void PlayerStateStorage::Save(const PlayerUuid& a_Uuid, const PlayerPose& a_Pose, const CreativeHotbar& a_Hotbar) const {
    std::filesystem::create_directories(m_Directory);
    const auto Path = PathFor(a_Uuid);
    auto       Temp = Path;
    Temp += ".tmp";

    // 完整写出后替换旧存档，写入失败时保留旧文件。
    std::ofstream Output;
    Output.exceptions(std::ios::failbit | std::ios::badbit);
    Output.imbue(std::locale::classic());
    Output.open(Temp, std::ios::trunc);
    Output << StateFormat << ' ' << std::setprecision(std::numeric_limits<double>::max_digits10) << a_Pose.X << ' ' << a_Pose.Y << ' ' << a_Pose.Z
           << '\n';
    Output << std::setprecision(std::numeric_limits<float>::max_digits10) << a_Pose.Yaw << ' ' << a_Pose.Pitch << ' ' << a_Hotbar.SelectedSlot
           << '\n';
    // 未跟踪的物品只有占位标记，Block 为 Air，重连时不会恢复该标记。
    for (const auto& Item : a_Hotbar.Items) { Output << Item.Count << '*' << BlockNames[static_cast<std::size_t>(Item.Block)] << '\n'; }
    Output.close();
    std::filesystem::rename(Temp, Path);
}
