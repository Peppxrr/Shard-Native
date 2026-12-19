// Derived from OBS Studio 32.2.1 plugins/win-capture/game-capture.c,
// GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors.
#include "capture/windows/hook/hook_surface.h"

#include <emmintrin.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace shard::hook {

namespace {

std::string hresultError(const char* what, HRESULT hr)
{
  char text[128];
  std::snprintf(text, sizeof(text), "%s (0x%08lX)", what, static_cast<unsigned long>(hr));
  return text;
}

uint32_t bytesPerPixel(DXGI_FORMAT format)
{
  switch (format) {
  case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
  case DXGI_FORMAT_R16G16B16A16_UNORM: return 8;
  case DXGI_FORMAT_B5G6R5_UNORM:
  case DXGI_FORMAT_B5G5R5A1_UNORM: return 2;
  default: return 4;
  }
}

// Expands 5/6-bit channels the way OBS does: the missing low bits are set to
// half their range, which is the middle of the values the pixel can stand for.
uint32_t expand565(uint32_t pixel)
{
  const uint32_t blue = (pixel & 0x1F) << 3 | 3;
  const uint32_t green = (pixel >> 5 & 0x3F) << 2 | 1;
  const uint32_t red = (pixel >> 11) << 3 | 3;
  return 0xFF000000 | red << 16 | green << 8 | blue;
}

uint32_t expand5551(uint32_t pixel)
{
  const uint32_t blue = (pixel & 0x1F) << 3 | 3;
  const uint32_t green = (pixel >> 5 & 0x1F) << 3 | 3;
  const uint32_t red = (pixel >> 10 & 0x1F) << 3 | 3;
  return (pixel & 0x8000 ? 0xFF000000 : 0) | red << 16 | green << 8 | blue;
}

__m128i expand565(__m128i pixels)
{
  const __m128i blue = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0x1F)), 3);
  const __m128i green = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0x7E0)), 5);
  const __m128i red = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0xF800)), 8);
  return _mm_or_si128(_mm_or_si128(blue, green), _mm_or_si128(red, _mm_set1_epi32(static_cast<int>(0xFF030103))));
}

__m128i expand5551(__m128i pixels)
{
  const __m128i blue = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0x1F)), 3);
  const __m128i green = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0x3E0)), 6);
  const __m128i red = _mm_slli_epi32(_mm_and_si128(pixels, _mm_set1_epi32(0x7C00)), 9);
  // Bit 15 moved to the sign bit and smeared over the alpha byte.
  const __m128i alpha = _mm_and_si128(_mm_srai_epi32(_mm_slli_epi32(pixels, 16), 7),
                                      _mm_set1_epi32(static_cast<int>(0xFF000000)));
  return _mm_or_si128(_mm_or_si128(blue, green), _mm_or_si128(_mm_or_si128(red, alpha), _mm_set1_epi32(0x030303)));
}

template <typename Vector, typename Scalar>
void expandImage(const uint8_t* source, uint32_t sourcePitch, uint8_t* target, uint32_t targetPitch, uint32_t width,
                 uint32_t height, Vector vector, Scalar scalar)
{
  const __m128i zero = _mm_setzero_si128();
  for (uint32_t y = 0; y < height; ++y) {
    const uint8_t* in = source + size_t{sourcePitch} * y;
    uint8_t* out = target + size_t{targetPitch} * y;
    uint32_t x = 0;
    for (; x + 8 <= width; x += 8, in += 16, out += 32) {
      const __m128i pixels = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out), vector(_mm_unpacklo_epi16(pixels, zero)));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16), vector(_mm_unpackhi_epi16(pixels, zero)));
    }
    for (; x < width; ++x, in += 2, out += 4) {
      uint16_t pixel;
      std::memcpy(&pixel, in, sizeof(pixel));
      const uint32_t expanded = scalar(pixel);
      std::memcpy(out, &expanded, sizeof(expanded));
    }
  }
}

} // namespace

DXGI_FORMAT surfaceViewFormat(DXGI_FORMAT resource)
{
  switch (resource) {
  case DXGI_FORMAT_R8G8B8A8_TYPELESS:
  case DXGI_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
  case DXGI_FORMAT_B8G8R8A8_TYPELESS:
  case DXGI_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
  case DXGI_FORMAT_B8G8R8X8_TYPELESS:
  case DXGI_FORMAT_B8G8R8X8_UNORM: return DXGI_FORMAT_B8G8R8X8_UNORM;
  case DXGI_FORMAT_R10G10B10A2_UNORM:
  case DXGI_FORMAT_R16G16B16A16_UNORM:
  case DXGI_FORMAT_R16G16B16A16_FLOAT:
  case DXGI_FORMAT_R32G32B32A32_FLOAT: return resource;
  default: return DXGI_FORMAT_UNKNOWN;
  }
}

gpu::ColorSpace surfaceColorSpace(DXGI_FORMAT view, bool displayHdr)
{
  if (view == DXGI_FORMAT_R16G16B16A16_FLOAT)
    return gpu::ColorSpace::Scrgb;
  if (view == DXGI_FORMAT_R10G10B10A2_UNORM && displayHdr)
    return gpu::ColorSpace::Hdr10Pq;
  return gpu::ColorSpace::Srgb;
}

bool is16BitFormat(DXGI_FORMAT format)
{
  return format == DXGI_FORMAT_B5G5R5A1_UNORM || format == DXGI_FORMAT_B5G6R5_UNORM;
}

void expand16BitImage(DXGI_FORMAT format, const uint8_t* source, uint32_t sourcePitch, uint8_t* target,
                      uint32_t targetPitch, uint32_t width, uint32_t height)
{
  if (format == DXGI_FORMAT_B5G6R5_UNORM)
    expandImage(source, sourcePitch, target, targetPitch, width, height,
                [](__m128i pixels) { return expand565(pixels); }, [](uint32_t pixel) { return expand565(pixel); });
  else
    expandImage(source, sourcePitch, target, targetPitch, width, height,
                [](__m128i pixels) { return expand5551(pixels); }, [](uint32_t pixel) { return expand5551(pixel); });
}

HookSurface::OpenResult HookSurface::open(const TargetObjects& objects, const HookInfo& info, HWND window,
                                          ID3D11Device* device, std::shared_ptr<HookSurface>& surface,
                                          std::string& error)
{
  if (!info.cx || !info.cy || info.cx > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
      info.cy > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) {
    error = "invalid size " + std::to_string(info.cx) + "x" + std::to_string(info.cy);
    return OpenResult::Failed;
  }

  // Usually our window, but the hook latches whichever swap chain of the
  // process presents first, and a swap chain can sit in a child window.
  const HWND hooked = reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(info.window)));
  UniqueHandle map;
  uint64_t owner = 0;
  DWORD code = 0;
  for (const HWND candidate : {window, hooked, GetAncestor(hooked, GA_ROOT)}) {
    owner = reinterpret_cast<uintptr_t>(candidate);
    map = objects.openTextureMap(owner, info.mapId);
    if (map)
      break;
    code = GetLastError();
  }
  if (!map) {
    if (code == ERROR_FILE_NOT_FOUND)
      return OpenResult::Retry;
    error = "cannot open the capture mapping (" + std::to_string(code) + ")";
    return OpenResult::Failed;
  }

  auto created = std::make_shared<HookSurface>();
  created->memory_ = MappedView(map.get());
  if (!created->memory_ || created->memory_.size() < sizeof(SharedMemoryHeader)) {
    error = "cannot map the capture data (" + std::to_string(GetLastError()) + ")";
    return OpenResult::Failed;
  }
  created->device_ = device;
  created->width_ = info.cx;
  created->height_ = info.cy;
  created->flipY_ = info.flip != 0;
  const OpenResult result = info.type == CaptureType::Memory ? created->openMemory(objects, info, error)
                                                             : created->openTexture(info, error);
  if (result == OpenResult::Ok)
    surface = std::move(created);
  if (result == OpenResult::NotShareable) {
    // The hook frees the mapping together with the texture. If it is gone now
    // that we have let go of it, the texture was too: the game was faster.
    map.reset();
    if (!objects.openTextureMap(owner, info.mapId))
      return OpenResult::Retry;
  }
  return result;
}

bool HookSurface::createView(DXGI_FORMAT resourceFormat, std::string& error)
{
  viewFormat_ = surfaceViewFormat(resourceFormat);
  if (viewFormat_ == DXGI_FORMAT_UNKNOWN) {
    error = "unsupported surface format " + std::to_string(resourceFormat);
    return false;
  }
  const CD3D11_SHADER_RESOURCE_VIEW_DESC desc(D3D11_SRV_DIMENSION_TEXTURE2D, viewFormat_, 0, 1);
  const HRESULT hr = device_->CreateShaderResourceView(texture_.Get(), &desc, &view_);
  if (FAILED(hr)) {
    error = hresultError("cannot create a view of the captured texture", hr);
    return false;
  }
  return true;
}

HookSurface::OpenResult HookSurface::openTexture(const HookInfo&, std::string& error)
{
  const uint32_t handle = static_cast<const SharedTextureHeader*>(memory_.data())->textureHandle;
  memory_.reset();
  const HRESULT hr = device_->OpenSharedResource(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle)),
                                                 IID_PPV_ARGS(&texture_));
  if (FAILED(hr)) {
    error = hresultError("cannot open the shared texture", hr);
    return device_->GetDeviceRemovedReason() == S_OK ? OpenResult::NotShareable : OpenResult::Failed;
  }
  D3D11_TEXTURE2D_DESC desc = {};
  texture_->GetDesc(&desc);
  width_ = desc.Width;
  height_ = desc.Height;
  if (!createView(desc.Format, error))
    return OpenResult::Failed;
  // The hook copies the present that created the surface into it before the
  // game continues.
  hasContent_ = true;
  return OpenResult::Ok;
}

HookSurface::OpenResult HookSurface::openMemory(const TargetObjects& objects, const HookInfo& info, std::string& error)
{
  sourceFormat_ = static_cast<DXGI_FORMAT>(info.format);
  sourcePitch_ = info.pitch;
  const bool expand = is16BitFormat(sourceFormat_);
  const DXGI_FORMAT textureFormat = expand ? DXGI_FORMAT_B8G8R8A8_UNORM : surfaceViewFormat(sourceFormat_);
  if (textureFormat == DXGI_FORMAT_UNKNOWN) {
    error = "unsupported surface format " + std::to_string(info.format);
    return OpenResult::Failed;
  }

  // Everything below is read from memory the game can write: bound it by what
  // is really mapped.
  const auto* header = static_cast<const SharedMemoryHeader*>(memory_.data());
  imageOffsets_[0] = header->texture1Offset;
  imageOffsets_[1] = header->texture2Offset;
  const uint64_t imageSize = uint64_t{info.pitch} * info.cy;
  const bool fits = info.pitch >= uint64_t{info.cx} * bytesPerPixel(sourceFormat_) &&
                    std::all_of(std::begin(imageOffsets_), std::end(imageOffsets_), [&](uint32_t offset) {
                      return offset >= sizeof(SharedMemoryHeader) && offset + imageSize <= memory_.size();
                    });
  if (!fits) {
    error = "inconsistent shared-memory layout";
    return OpenResult::Failed;
  }

  mutexes_[0] = objects.openMutex(kMutexTexture1);
  mutexes_[1] = objects.openMutex(kMutexTexture2);
  if (!mutexes_[0] || !mutexes_[1]) {
    error = "cannot open the texture mutexes (" + std::to_string(GetLastError()) + ")";
    return OpenResult::Failed;
  }

  const CD3D11_TEXTURE2D_DESC desc(textureFormat, info.cx, info.cy, 1, 1, D3D11_BIND_SHADER_RESOURCE,
                                   D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
  const HRESULT hr = device_->CreateTexture2D(&desc, nullptr, &texture_);
  if (FAILED(hr)) {
    error = hresultError("cannot create the capture texture", hr);
    return OpenResult::Failed;
  }
  return createView(textureFormat, error) ? OpenResult::Ok : OpenResult::Failed;
}

bool HookSurface::update(ID3D11DeviceContext* context)
{
  // A shared texture is written by the game's GPU queue without any signal:
  // every tick may show a new image.
  if (!memory_)
    return true;

  const auto* header = static_cast<const volatile SharedMemoryHeader*>(memory_.data());
  int image = header->lastTexture;
  if (image != 0 && image != 1)
    return false;
  // The hook locks an image while it writes. If the newest is being replaced,
  // the other one is complete.
  if (!signalled(mutexes_[image].get())) {
    image ^= 1;
    if (!signalled(mutexes_[image].get()))
      return false;
  }
  // The same index can hold a newer image (the hook captures up to twice per
  // output frame), so it is copied on every tick.
  D3D11_MAPPED_SUBRESOURCE map = {};
  const bool mapped = SUCCEEDED(context->Map(texture_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map));
  if (mapped) {
    const uint8_t* source = static_cast<const uint8_t*>(memory_.data()) + imageOffsets_[image];
    uint8_t* target = static_cast<uint8_t*>(map.pData);
    if (is16BitFormat(sourceFormat_)) {
      expand16BitImage(sourceFormat_, source, sourcePitch_, target, map.RowPitch, width_, height_);
    } else if (map.RowPitch == sourcePitch_) {
      std::memcpy(target, source, size_t{sourcePitch_} * height_);
    } else {
      const size_t row = size_t{width_} * bytesPerPixel(sourceFormat_);
      for (uint32_t y = 0; y < height_; ++y)
        std::memcpy(target + size_t{map.RowPitch} * y, source + size_t{sourcePitch_} * y, row);
    }
    context->Unmap(texture_.Get(), 0);
    hasContent_ = true;
  }
  ReleaseMutex(mutexes_[image].get());
  return mapped;
}

} // namespace shard::hook
