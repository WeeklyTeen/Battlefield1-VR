#pragma once

#include <string>
#include <cstdint>

namespace bf1vr::render {

// 高性能零依赖保存 RGBA/BGRA 像素为标准无损 PNG 图片
bool SaveRgbaToPng(const std::string& filePath,
                   uint32_t width,
                   uint32_t height,
                   const uint8_t* pixels,
                   uint32_t rowPitch,
                   bool isBgra = false,
                   bool downsample2x = false);

} // namespace bf1vr::render
