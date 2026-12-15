#pragma once

// The one place the version is written down. CMake reads it from here
// (CMakeLists.txt), a release tag must match it (.github/workflows/
// release.yml), and CHANGELOG.md says what each number means.
//
// The event stream is the engine's interface to everything downstream, so a
// change to what events are emitted, or to the layout of ob::Event, is a
// breaking change and moves the minor number while the major is 0.

#define OB_VERSION_MAJOR 0
#define OB_VERSION_MINOR 2
#define OB_VERSION_PATCH 0
#define OB_VERSION_STRING "0.2.0"

namespace ob {

inline constexpr int kVersionMajor = OB_VERSION_MAJOR;
inline constexpr int kVersionMinor = OB_VERSION_MINOR;
inline constexpr int kVersionPatch = OB_VERSION_PATCH;
inline constexpr const char* kVersion = OB_VERSION_STRING;

}  // namespace ob
