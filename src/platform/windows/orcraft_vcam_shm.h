#pragma once

#include <cstdint>

namespace orcraft_vcam {
  inline constexpr uint32_t SHM_MAGIC = 0x4F435643u;  // "OCVC"
  inline constexpr uint32_t MAX_WIDTH = 1280;
  inline constexpr uint32_t MAX_HEIGHT = 720;
  inline constexpr uint32_t FRAME_BYTES = MAX_WIDTH * MAX_HEIGHT * 3;  // BGR24

  inline constexpr const wchar_t *SHM_NAME_GLOBAL = L"Global\\OrcraftVirtualCam";
  inline constexpr const wchar_t *SHM_NAME_LOCAL = L"Local\\OrcraftVirtualCam";

  struct SharedCameraBuffer {
    uint32_t magic;
    volatile long seq;
    uint32_t width;
    uint32_t height;
    uint32_t active;
    uint32_t reserved;
    uint8_t bgr24[FRAME_BYTES];
  };
}  // namespace orcraft_vcam
