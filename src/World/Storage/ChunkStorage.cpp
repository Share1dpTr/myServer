#include "ChunkStorage.h"

#include "BlockNames.h"

#include <algorithm>
#include <cerrno>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace {

constexpr std::string_view Format   = "myServer-chunk-edits-v1";
constexpr auto             Width    = ChunkData::SectionSize;
constexpr auto             Columns  = ChunkData::ColumnCount;
constexpr auto             Capacity = Columns * ChunkData::Height;

std::string FileName(ChunkCoordinates a_Chunk) {
    return std::to_string(a_Chunk.X) + "_" + std::to_string(a_Chunk.Z) + ".chunk";
}

}  // namespace

ChunkStorage::ChunkStorage(std::filesystem::path a_Directory) : m_Directory(std::move(a_Directory)) {
    // 只获取文件锁，读取Edits到内存交给 FindOrLoad()

    std::filesystem::create_directories(m_Directory);
    m_LockFd = open((m_Directory / ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (m_LockFd < 0) { throw std::system_error(errno, std::generic_category(), "open world lock"); }
    if (flock(m_LockFd, LOCK_EX | LOCK_NB) < 0) {
        const int Error = errno;
        close(m_LockFd);
        throw std::system_error(Error, std::generic_category(), "lock world directory");
    }
}

ChunkStorage::~ChunkStorage() {
    close(m_LockFd);
}

ChunkStorage::Edits ChunkStorage::ReadChunkEdits(const std::filesystem::path& a_Path) {
    std::ifstream    Input(a_Path);
    const auto       Invalid = [&] { return std::runtime_error("Invalid chunk save: " + a_Path.string()); };
    ChunkCoordinates Coordinates{};
    std::string      Version;
    std::size_t      Count = 0;
    if (!(Input >> Version >> Coordinates.X >> Coordinates.Z >> Count) || Version != Format || Count > Capacity ||
        a_Path.filename() != FileName(Coordinates)) {
        throw Invalid();
    }
    Edits Changes;
    for (std::size_t i = 0; i < Count; ++i) {
        std::size_t Index = 0;
        std::string Name;
        if (!(Input >> Index >> Name) || Index >= Capacity) { throw Invalid(); }
        const auto Block = std::ranges::find(BlockNames, Name);
        if (Block == BlockNames.end() || !Changes.emplace(Index, static_cast<BlockType>(Block - BlockNames.begin())).second) { throw Invalid(); }
    }
    Input >> std::ws;
    if (!Input.eof() || Input.bad()) { throw Invalid(); }
    return Changes;
}

// 从内存和磁盘中查找
std::shared_ptr<const ChunkStorage::Edits> ChunkStorage::FindOrLoad(ChunkCoordinates a_Chunk) const {
    {
        // 从内存中查找
        const std::lock_guard Lock(m_Mutex);
        if (const auto It = m_Chunks.find(a_Chunk); It != m_Chunks.end()) { return It->second; }
    }

    // 从磁盘中查找
    //  只把确实不存在的文件视为新地形。解析或读取失败时不缓存，避免覆盖损坏的存档。

    const auto                   Path   = m_Directory / FileName(a_Chunk);
    const auto                   Status = std::filesystem::symlink_status(Path);
    std::shared_ptr<const Edits> Changes;
    if (Status.type() != std::filesystem::file_type::not_found) {
        if (!std::filesystem::is_regular_file(Status)) { throw std::runtime_error("Not a regular chunk save: " + Path.string()); }
        Changes = std::make_shared<Edits>(ReadChunkEdits(Path));
    }

    // 缓存空结果，避免第一次同步写入时在世界锁内再次查盘。不能覆盖并发发布的版本。
    const std::lock_guard Lock(m_Mutex);
    return m_Chunks.try_emplace(a_Chunk, std::move(Changes)).first->second;
}

void ChunkStorage::Forget(ChunkCoordinates a_Chunk) noexcept {
    const std::lock_guard Lock(m_Mutex);
    m_Chunks.erase(a_Chunk);
}

std::size_t ChunkStorage::CachedChunkCount() const {
    const std::lock_guard Lock(m_Mutex);
    return m_Chunks.size();
}

// 在地形上恢复已保存的修改。
void ChunkStorage::Apply(ChunkData& a_Chunk) const {
    const auto Changes = FindOrLoad(a_Chunk.m_Coordinates);
    if (!Changes) { return; }
    for (const auto& [Index, Block] : *Changes) {
        const ChunkData::BlockEdit Edit{static_cast<std::int32_t>(Index % Width), ChunkData::MinY + static_cast<std::int32_t>(Index / Columns),
                                        static_cast<std::int32_t>(Index / Width % Width), Block};
        a_Chunk.SetBlock(Edit.LocalX, Edit.Y, Edit.LocalZ, Edit.Block);
    }
}

void ChunkStorage::SaveBlocks(ChunkCoordinates a_Chunk, std::span<const ChunkData::BlockEdit> a_Edits) {
    const auto Changes = FindOrLoad(a_Chunk);
    auto       Updated = Changes ? std::make_shared<Edits>(*Changes) : std::make_shared<Edits>();
    for (const auto& Edit : a_Edits) {
        const auto Index  = static_cast<std::size_t>(Edit.Y - ChunkData::MinY) * Columns + Edit.LocalZ * Width + Edit.LocalX;
        (*Updated)[Index] = Edit.Block;
    }

    const auto Path = m_Directory / FileName(a_Chunk);
    auto       Temp = Path;
    Temp += ".tmp";
    std::ofstream Output;
    Output.exceptions(std::ios::failbit | std::ios::badbit);
    Output.open(Temp, std::ios::trunc);
    Output << Format << ' ' << a_Chunk.X << ' ' << a_Chunk.Z << ' ' << Updated->size() << '\n';
    for (const auto& [Position, Block] : *Updated) { Output << Position << ' ' << BlockNames[static_cast<std::size_t>(Block)] << '\n'; }
    Output.close();
    std::filesystem::rename(Temp, Path);
    const std::lock_guard Lock(m_Mutex);
    m_Chunks[a_Chunk] = std::move(Updated);
}
