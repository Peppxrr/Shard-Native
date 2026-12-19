// Payload verification, ported from Shard's old patches/obs-game-capture.patch.
#include "capture/windows/hook/hook_payload.h"

#include "hook_payload_pins.h" // generated
#include "platform/windows/win_util.h"

#include <nlohmann/json.hpp>

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <span>
#include <utility>

namespace shard::hook {

namespace {

namespace fs = std::filesystem;
using win::utf8FromWide;

constexpr std::array<const char*, 4> kSignedFiles = {"graphics-hook64.dll", "graphics-hook32.dll",
                                                     "inject-helper64.exe", "inject-helper32.exe"};

std::string hex(std::span<const uint8_t> bytes, const char* digits)
{
  std::string out;
  out.reserve(bytes.size() * 2);
  for (const uint8_t byte : bytes) {
    out += digits[byte >> 4];
    out += digits[byte & 15];
  }
  return out;
}

std::string windowsError(const char* what, DWORD code) { return std::string(what) + " (" + std::to_string(code) + ")"; }

bool readFile(HANDLE file, std::vector<uint8_t>& bytes)
{
  LARGE_INTEGER size = {};
  if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 64 * 1024 * 1024)
    return false;
  bytes.resize(static_cast<size_t>(size.QuadPart));
  DWORD read = 0;
  return ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size();
}

std::string sha256(std::span<const uint8_t> bytes)
{
  BCRYPT_HASH_HANDLE hash = nullptr;
  std::array<uint8_t, 32> digest = {};
  if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) < 0)
    return {};
  const bool ok = BCryptHashData(hash, const_cast<PUCHAR>(bytes.data()), static_cast<ULONG>(bytes.size()), 0) >= 0 &&
                  BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
  BCryptDestroyHash(hash);
  return ok ? hex(digest, "0123456789abcdef") : std::string();
}

WORD peMachine(std::span<const uint8_t> bytes)
{
  IMAGE_DOS_HEADER dos = {};
  if (bytes.size() < sizeof(dos))
    return 0;
  std::memcpy(&dos, bytes.data(), sizeof(dos));
  struct {
    DWORD signature;
    IMAGE_FILE_HEADER file;
  } nt = {};
  if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
      static_cast<size_t>(dos.e_lfanew) + sizeof(nt) > bytes.size())
    return 0;
  std::memcpy(&nt, bytes.data() + dos.e_lfanew, sizeof(nt));
  return nt.signature == IMAGE_NT_SIGNATURE ? nt.file.Machine : WORD{0};
}

// Verifies the embedded signature and reads the certificate from that same
// verification, not from a second parse of the file.
bool verifySigner(const fs::path& path, HANDLE file, const std::string& signer, const std::string& thumbprint,
                  std::string& error)
{
  WINTRUST_FILE_INFO fileInfo = {};
  fileInfo.cbStruct = sizeof(fileInfo);
  fileInfo.pcwszFilePath = path.c_str();
  fileInfo.hFile = file;
  WINTRUST_DATA trust = {};
  trust.cbStruct = sizeof(trust);
  trust.dwUIChoice = WTD_UI_NONE;
  // No network: capture must work offline, and the certificate is pinned.
  trust.fdwRevocationChecks = WTD_REVOKE_NONE;
  trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
  trust.dwUnionChoice = WTD_CHOICE_FILE;
  trust.pFile = &fileInfo;
  trust.dwStateAction = WTD_STATEACTION_VERIFY;
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  const HWND noWindow = static_cast<HWND>(INVALID_HANDLE_VALUE);

  const LONG status = WinVerifyTrust(noWindow, &action, &trust);
  bool ok = false;
  if (status != ERROR_SUCCESS) {
    char text[64];
    std::snprintf(text, sizeof(text), "Authenticode status 0x%08lX", static_cast<unsigned long>(status));
    error = text;
  } else {
    CRYPT_PROVIDER_DATA* provider = WTHelperProvDataFromStateData(trust.hWVTStateData);
    CRYPT_PROVIDER_SGNR* providerSigner = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
    CRYPT_PROVIDER_CERT* certificate = providerSigner ? WTHelperGetProvCertFromChain(providerSigner, 0) : nullptr;
    std::array<uint8_t, 20> sha1 = {};
    DWORD sha1Size = static_cast<DWORD>(sha1.size());
    wchar_t name[256] = {};
    if (!certificate || !certificate->pCert ||
        !CertGetCertificateContextProperty(certificate->pCert, CERT_SHA1_HASH_PROP_ID, sha1.data(), &sha1Size) ||
        CertGetNameStringW(certificate->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name,
                           static_cast<DWORD>(std::size(name))) <= 1) {
      error = windowsError("cannot read the signing certificate", GetLastError());
    } else {
      const std::string actual = hex(sha1, "0123456789ABCDEF");
      const std::string actualName = utf8FromWide(name);
      ok = actual == thumbprint && actualName == signer;
      if (!ok)
        error = "signed by \"" + actualName + "\"/" + actual + ", expected \"" + signer + "\"/" + thumbprint;
    }
  }
  trust.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(noWindow, &action, &trust);
  return ok;
}

// Links resolved, so a junction planted in the payload directory cannot lead
// the helper to a file somewhere else.
fs::path finalPath(const fs::path& path)
{
  const UniqueHandle handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
  wchar_t buffer[2048];
  const DWORD length = handle ? GetFinalPathNameByHandleW(handle.get(), buffer, static_cast<DWORD>(std::size(buffer)),
                                                          FILE_NAME_NORMALIZED | VOLUME_NAME_DOS)
                              : 0;
  if (!length || length >= std::size(buffer))
    return {};
  std::wstring result(buffer, length);
  // The inject helper passes the path to LoadLibraryW in the target; plain
  // drive paths are what OBS uses there.
  if (result.rfind(L"\\\\?\\UNC\\", 0) == 0)
    result = L"\\\\" + result.substr(8);
  else if (result.rfind(L"\\\\?\\", 0) == 0)
    result = result.substr(4);
  return result;
}

UniqueHandle openMatching(const fs::path& path, const std::string& expected, std::vector<uint8_t>& bytes,
                          std::string& error, FileCheck* check)
{
  if (check)
    *check = FileCheck::Unreadable;
  // Sharing only reads keeps the file as it is until the handle is closed. The
  // Windows loader opens programs and DLLs for reading, so it is not affected.
  UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr));
  if (!file) {
    const DWORD code = GetLastError();
    error = windowsError(code == ERROR_FILE_NOT_FOUND
                             ? "file not found; security software may have removed it"
                             : "file cannot be opened; security software may be blocking it",
                         code);
    return {};
  }
  if (!readFile(file.get(), bytes)) {
    error = windowsError("file cannot be read", GetLastError());
    return {};
  }
  const std::string hash = sha256(bytes);
  const bool matches = hash == expected;
  if (!matches)
    error = "SHA-256 " + (hash.empty() ? std::string("unavailable") : hash) + ", expected " + expected;
  if (check)
    *check = matches ? FileCheck::Ok : FileCheck::Rejected;
  return matches ? std::move(file) : UniqueHandle();
}

} // namespace

const PayloadFile* PayloadManifest::find(std::string_view name) const
{
  const auto it = std::find_if(files.begin(), files.end(), [&](const PayloadFile& file) { return file.name == name; });
  return it == files.end() ? nullptr : &*it;
}

std::optional<PayloadManifest> parsePayloadManifest(const std::string& json, std::string& error)
{
  try {
    const auto root = nlohmann::json::parse(json);
    PayloadManifest manifest;
    manifest.obsVersion = root.at("obsVersion").get<std::string>();
    manifest.obsCommit = root.at("obsCommit").get<std::string>();
    manifest.signer = root.at("signer").get<std::string>();
    for (const auto& [name, file] : root.at("files").items()) {
      PayloadFile entry{name, file.at("sha256").get<std::string>(), file.at("signerThumbprint").get<std::string>()};
      std::transform(entry.sha256.begin(), entry.sha256.end(), entry.sha256.begin(),
                     [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
      std::transform(entry.signerThumbprint.begin(), entry.signerThumbprint.end(), entry.signerThumbprint.begin(),
                     [](char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); });
      if (entry.sha256.size() != 64 || entry.signerThumbprint.size() != 40) {
        error = "malformed pin for " + name;
        return std::nullopt;
      }
      manifest.files.push_back(std::move(entry));
    }
    return manifest;
  } catch (const std::exception& e) {
    error = e.what();
    return std::nullopt;
  }
}

const PayloadManifest& pinnedManifest()
{
  static const PayloadManifest manifest = [] {
    std::string error;
    return parsePayloadManifest(kPinnedManifestJson, error).value_or(PayloadManifest{});
  }();
  return manifest;
}

UniqueHandle openPinnedFile(const fs::path& path, const std::string& sha256Hex, std::string& error, FileCheck* check)
{
  std::vector<uint8_t> bytes;
  return openMatching(path, sha256Hex, bytes, error, check);
}

UniqueHandle openPayloadFile(const fs::path& path, const PayloadFile& expected, const std::string& signer,
                             std::string& error, FileCheck* check)
{
  std::vector<uint8_t> bytes;
  UniqueHandle file = openMatching(path, expected.sha256, bytes, error, check);
  if (!file)
    return {};
  const WORD machine = expected.name.find("64") != std::string::npos ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
  if (peMachine(bytes) != machine) {
    error = "wrong processor architecture";
  } else {
    SetFilePointer(file.get(), 0, nullptr, FILE_BEGIN);
    if (verifySigner(path, file.get(), signer, expected.signerThumbprint, error))
      return file;
  }
  if (check)
    *check = FileCheck::Rejected;
  return {};
}

std::shared_ptr<HookPayload> HookPayload::open(const fs::path& directory, std::string& error)
{
  const fs::path resolved = finalPath(directory);
  if (resolved.empty()) {
    error = "directory not found: " + utf8FromWide(directory.c_str());
    return nullptr;
  }
  std::ifstream stream(resolved / "manifest.json", std::ios::binary);
  const std::string json((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
  std::string parseError;
  const auto manifest = parsePayloadManifest(json, parseError);
  if (!manifest) {
    error = "manifest.json: " + (json.empty() ? std::string("missing") : parseError);
    return nullptr;
  }
  // The installed manifest is only a description of the files. Trust comes
  // from the pins compiled into this binary.
  if (!(*manifest == pinnedManifest())) {
    error = "manifest.json does not match the OBS " + pinnedManifest().obsVersion + " payload this build pins";
    return nullptr;
  }
  std::shared_ptr<HookPayload> payload(new HookPayload(resolved));
  for (const char* name : kSignedFiles) {
    if (!payload->openVerified(resolved / name, error)) {
      error = std::string(name) + ": " + error;
      return nullptr;
    }
  }
  return payload;
}

fs::path HookPayload::hookDll(bool is64Bit) const
{
  return directory_ / (is64Bit ? "graphics-hook64.dll" : "graphics-hook32.dll");
}

fs::path HookPayload::injectHelper(bool is64Bit) const
{
  return directory_ / (is64Bit ? "inject-helper64.exe" : "inject-helper32.exe");
}

UniqueHandle HookPayload::openVerified(const fs::path& file, std::string& error, FileCheck* check) const
{
  if (check)
    *check = FileCheck::Rejected;
  const PayloadFile* expected = pinnedManifest().find(file.filename().string());
  if (!expected) {
    error = "not a pinned payload file";
    return {};
  }
  UniqueHandle handle = openPayloadFile(file, *expected, pinnedManifest().signer, error, check);
  // Asked while the file is held, so the answer is about this very file.
  if (handle && _wcsicmp(finalPath(file).c_str(), file.c_str()) != 0) {
    error = "resolves to a file outside the payload directory";
    if (check)
      *check = FileCheck::Rejected;
    return {};
  }
  return handle;
}

} // namespace shard::hook
