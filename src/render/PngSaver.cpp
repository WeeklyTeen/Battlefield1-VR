#include "PngSaver.hpp"
#include <fstream>
#include <vector>
#include <cstring>

namespace bf1vr::render {

static uint32_t s_crcTable[256];
static bool s_crcInit = false;

static void InitCrcTable() {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320L ^ (c >> 1)) : (c >> 1);
        }
        s_crcTable[i] = c;
    }
    s_crcInit = true;
}

static uint32_t UpdateCrc32(uint32_t crc, const uint8_t* data, size_t length) {
    if (!s_crcInit) InitCrcTable();
    for (size_t i = 0; i < length; i++) {
        crc = s_crcTable[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc;
}

static uint32_t CalculateCrc32(const uint8_t* data, size_t length) {
    return UpdateCrc32(0xFFFFFFFF, data, length) ^ 0xFFFFFFFF;
}

static uint32_t CalculateAdler32(const uint8_t* data, size_t length) {
    uint32_t s1 = 1;
    uint32_t s2 = 0;
    const uint32_t MOD_ADLER = 65521;
    for (size_t i = 0; i < length; i++) {
        s1 = (s1 + data[i]) % MOD_ADLER;
        s2 = (s2 + s1) % MOD_ADLER;
    }
    return (s2 << 16) | s1;
}

static void WriteBe32(std::vector<uint8_t>& buf, uint32_t val) {
    buf.push_back(static_cast<uint8_t>((val >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((val >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((val >> 8) & 0xFF));
    buf.push_back(static_cast<uint8_t>(val & 0xFF));
}

static void AppendChunk(std::vector<uint8_t>& png, const char* tag, const uint8_t* data, size_t length) {
    WriteBe32(png, static_cast<uint32_t>(length));

    size_t tagPos = png.size();
    png.push_back(static_cast<uint8_t>(tag[0]));
    png.push_back(static_cast<uint8_t>(tag[1]));
    png.push_back(static_cast<uint8_t>(tag[2]));
    png.push_back(static_cast<uint8_t>(tag[3]));

    if (length > 0 && data) {
        png.insert(png.end(), data, data + length);
    }

    uint32_t crc = CalculateCrc32(&png[tagPos], length + 4);
    WriteBe32(png, crc);
}

bool SaveRgbaToPng(const std::string& filePath,
                   uint32_t width,
                   uint32_t height,
                   const uint8_t* pixels,
                   uint32_t rowPitch,
                   bool isBgra,
                   bool downsample2x) {
    if (!pixels || width == 0 || height == 0) return false;

    uint32_t outW = downsample2x ? (width / 2) : width;
    uint32_t outH = downsample2x ? (height / 2) : height;
    if (outW == 0 || outH == 0) return false;

    // 1. 组装扫描行（每行前置 0 代表无滤波，紧随 RGBA 像素）
    size_t rawSize = static_cast<size_t>(outH) * (1 + static_cast<size_t>(outW) * 4);
    std::vector<uint8_t> rawData;
    rawData.reserve(rawSize);

    for (uint32_t y = 0; y < outH; ++y) {
        rawData.push_back(0); // Filter type: None

        uint32_t srcY = downsample2x ? (y * 2) : y;
        const uint8_t* srcRow = pixels + srcY * rowPitch;

        for (uint32_t x = 0; x < outW; ++x) {
            uint32_t srcX = downsample2x ? (x * 2) : x;
            const uint8_t* px = srcRow + srcX * 4;

            if (isBgra) {
                rawData.push_back(px[2]); // R
                rawData.push_back(px[1]); // G
                rawData.push_back(px[0]); // B
                rawData.push_back(255);   // A: 强制完全不透明，消除透明泛白
            } else {
                rawData.push_back(px[0]); // R
                rawData.push_back(px[1]); // G
                rawData.push_back(px[2]); // B
                rawData.push_back(255);   // A: 强制完全不透明
            }
        }
    }

    // 2. 组装无损 Deflate/Zlib 压缩数据流 (Store Blocks)
    std::vector<uint8_t> zlibStream;
    zlibStream.push_back(0x78); // CMF: Deflate, 32K window
    zlibStream.push_back(0x01); // FLG: FCHECK (30721 % 31 == 0)

    size_t pos = 0;
    size_t total = rawData.size();
    while (pos < total) {
        uint16_t chunkLen = static_cast<uint16_t>(std::min<size_t>(65535, total - pos));
        bool isLast = (pos + chunkLen >= total);
        zlibStream.push_back(isLast ? 0x01 : 0x00); // BFINAL & BTYPE (00 = no compression)

        // Little-endian LEN and NLEN
        zlibStream.push_back(static_cast<uint8_t>(chunkLen & 0xFF));
        zlibStream.push_back(static_cast<uint8_t>((chunkLen >> 8) & 0xFF));
        uint16_t nlen = ~chunkLen;
        zlibStream.push_back(static_cast<uint8_t>(nlen & 0xFF));
        zlibStream.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));

        zlibStream.insert(zlibStream.end(), &rawData[pos], &rawData[pos + chunkLen]);
        pos += chunkLen;
    }

    uint32_t adler = CalculateAdler32(rawData.data(), rawData.size());
    WriteBe32(zlibStream, adler);

    // 3. 构建标准 PNG 文件字节流
    std::vector<uint8_t> png;
    png.reserve(zlibStream.size() + 128);

    // PNG 签名
    const uint8_t pngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    png.insert(png.end(), pngSig, pngSig + 8);

    // IHDR Chunk
    std::vector<uint8_t> ihdrData;
    WriteBe32(ihdrData, outW);
    WriteBe32(ihdrData, outH);
    ihdrData.push_back(8); // Bit depth: 8
    ihdrData.push_back(6); // Color type: 6 (RGBA)
    ihdrData.push_back(0); // Compression method: 0
    ihdrData.push_back(0); // Filter method: 0
    ihdrData.push_back(0); // Interlace: 0
    AppendChunk(png, "IHDR", ihdrData.data(), ihdrData.size());

    // IDAT Chunk
    AppendChunk(png, "IDAT", zlibStream.data(), zlibStream.size());

    // IEND Chunk
    AppendChunk(png, "IEND", nullptr, 0);

    // 4. 写入磁盘文件
    std::ofstream file(filePath, std::ios::binary);
    if (!file.is_open()) return false;
    file.write(reinterpret_cast<const char*>(png.data()), png.size());
    return true;
}

} // namespace bf1vr::render
