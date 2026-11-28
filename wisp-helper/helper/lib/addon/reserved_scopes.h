// SPDX-License-Identifier: MIT
// The scopes the hierarchy leaves out, by exact name, at every depth, with everything under them: the transaction
// root, the class structure, and the converter's own scope for value IDs no declaration names. `$object_root` and the
// object scopes under it are listed (a `$hidden_class` under it stays out). The one list: the helper's dollar()
// (src/main.cpp), the library's knownSignals (both modes) and findNames (lib/addon/known_ids.cpp.inc) use it.
#pragma once
#include <string_view>
inline bool reservedScopeName(std::string_view n) {
  return n == "$trans_root" || n == "$hidden_class" || n == "$unreferenced_value_ids";
}
