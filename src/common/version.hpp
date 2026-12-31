#pragma once

namespace b2 {

// Which commit this was built from, such as "2026-12-31 fee9a9d". With "(changed)" when something was not in any commit yet.
// cmake/version.cmake writes it at each build.
const char* version_text();

}  // namespace b2
