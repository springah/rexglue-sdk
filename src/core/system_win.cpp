/**
 * @file        core/system_win.cpp
 * @brief       Windows implementations of rex/system.h platform helpers.
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <cwchar>
#include <string>
#include <vector>

#include <rex/logging.h>
#include <rex/string.h>
#include <rex/system.h>

#include "product_name.h"

namespace rex {

std::string ProductNameOf(void* module) {
  const auto handle = static_cast<HMODULE>(module);
  const HRSRC resource = ::FindResourceW(handle, MAKEINTRESOURCEW(VS_VERSION_INFO),
                                         MAKEINTRESOURCEW(16));  // RT_VERSION
  const HGLOBAL loaded = resource ? ::LoadResource(handle, resource) : nullptr;
  const void* bytes = loaded ? ::LockResource(loaded) : nullptr;
  if (!bytes) {
    return "";
  }
  // A copy: VerQueryValue may write to what it is given.
  const auto* begin = static_cast<const uint8_t*>(bytes);
  std::vector<uint8_t> info(begin, begin + ::SizeofResource(handle, resource));

  struct Translation {
    WORD language;
    WORD code_page;
  };
  Translation* translation = nullptr;
  UINT size = 0;
  if (!::VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation",
                        reinterpret_cast<void**>(&translation), &size) ||
      size < sizeof(Translation)) {
    return "";
  }
  wchar_t key[64];
  ::swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\ProductName", translation->language,
               translation->code_page);
  char16_t* name = nullptr;
  if (!::VerQueryValueW(info.data(), key, reinterpret_cast<void**>(&name), &size) || size == 0) {
    return "";
  }
  return rex::string::to_utf8(std::u16string_view(name));  // it ends with a zero
}

std::string ProgramName() {
  return ProductNameOf(nullptr);
}

void ShowSimpleMessageBox(SimpleMessageBoxType type, std::string_view message) {
  if (MessageBoxesOff()) {
    if (type == SimpleMessageBoxType::Error) {
      REXLOG_ERROR("message box (not shown): {}", message);
    } else {
      REXLOG_WARN("message box (not shown): {}", message);
    }
    return;
  }
  UINT flags = MB_OK | MB_TOPMOST | MB_SETFOREGROUND;
  switch (type) {
    case SimpleMessageBoxType::Help:
      flags |= MB_ICONINFORMATION;
      break;
    case SimpleMessageBoxType::Warning:
      flags |= MB_ICONWARNING;
      break;
    case SimpleMessageBoxType::Error:
      flags |= MB_ICONERROR;
      break;
  }
  auto wide = rex::string::to_utf16(message);
  auto title = rex::string::to_utf16(MessageBoxTitle(ProgramName()));
  ::MessageBoxW(nullptr, reinterpret_cast<const wchar_t*>(wide.c_str()),
                reinterpret_cast<const wchar_t*>(title.c_str()), flags);
}

}  // namespace rex
