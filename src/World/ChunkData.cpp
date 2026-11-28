#include "ChunkData.h"

ChunkData::Heightmap ChunkData::GetSurfaceHeights() const {
    Heightmap Heights{};
    for (std::size_t Column = 0; Column < ColumnCount; ++Column) {
        auto SurfaceHeight = Height;

        while ((SurfaceHeight > 0) && (m_Blocks[(SurfaceHeight - 1) * ColumnCount + Column] == BlockType::Air)) { --SurfaceHeight; }
        Heights[Column] = static_cast<std::uint16_t>(SurfaceHeight);
    }
    return Heights;
}
