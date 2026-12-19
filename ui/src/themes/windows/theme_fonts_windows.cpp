#include "themes/theme_fonts.h"

#include "platform/windows/win_util.h"

#include <dwrite.h>
#include <wrl/client.h>

#include <algorithm>

namespace shard::ui::themes {

using Microsoft::WRL::ComPtr;

namespace {

bool locate(IDWriteFont& font, InstalledFont& out)
{
  ComPtr<IDWriteFontFace> face;
  ComPtr<IDWriteFontFile> file;
  ComPtr<IDWriteFontFileLoader> loader;
  ComPtr<IDWriteLocalFontFileLoader> local;
  UINT32 count = 1, keySize = 0, length = 0;
  const void* key = nullptr;
  if (FAILED(font.CreateFontFace(&face)) || FAILED(face->GetFiles(&count, &file)) || count != 1 || !file || FAILED(file->GetReferenceKey(&key, &keySize)) ||
      FAILED(file->GetLoader(&loader)) || FAILED(loader.As(&local)) || FAILED(local->GetFilePathLengthFromKey(key, keySize, &length)))
    return false;
  std::wstring path(length + 1, L'\0');
  if (FAILED(local->GetFilePathFromKey(key, keySize, path.data(), length + 1)))
    return false;
  path.resize(length);
  out.path = path;
  out.face = static_cast<int>(face->GetIndex());
  return true;
}

} // namespace

std::vector<InstalledFont> findInstalledFont(const std::string& family)
{
  std::vector<InstalledFont> fonts;
  ComPtr<IDWriteFactory> factory;
  ComPtr<IDWriteFontCollection> collection;
  ComPtr<IDWriteFontFamily> found;
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
      FAILED(factory->GetSystemFontCollection(&collection)) || FAILED(collection->FindFamilyName(platform::widen(family).c_str(), &index, &exists)) || !exists ||
      FAILED(collection->GetFontFamily(index, &found)))
    return fonts;
  for (const int weight : {400, 500, 600, 700}) {
    ComPtr<IDWriteFont> font;
    if (FAILED(found->GetFirstMatchingFont(static_cast<DWRITE_FONT_WEIGHT>(weight), DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) ||
        font->GetSimulations() != DWRITE_FONT_SIMULATIONS_NONE)
      continue;
    const int actual = static_cast<int>(font->GetWeight());
    if (std::any_of(fonts.begin(), fonts.end(), [&](const InstalledFont& f) { return f.weight == actual; }))
      continue;
    InstalledFont out;
    out.weight = actual;
    if (locate(*font.Get(), out))
      fonts.push_back(std::move(out));
  }
  return fonts;
}

} // namespace shard::ui::themes
