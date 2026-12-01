#pragma once

#ifdef _WIN32

#include <string>

namespace agentkit_preview {

inline std::wstring QuoteWindowsArgument(const std::wstring& arg) {
  std::wstring quoted = L"\"";
  std::size_t slashes = 0;
  for (auto ch : arg) {
    if (ch == L'\\') { ++slashes; continue; }
    quoted.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
    quoted.push_back(ch);
    slashes = 0;
  }
  quoted.append(2 * slashes, L'\\');
  quoted.push_back(L'"');
  return quoted;
}

} // namespace agentkit_preview

#endif
