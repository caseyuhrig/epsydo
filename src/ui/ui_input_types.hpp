#pragma once

// Backend-independent keyboard, mouse-button, action, and modifier constants for src/ui/.
// Values match GLFW's standard input codes so GLFW callbacks can pass through directly
// without src/ui/ controls needing to include <GLFW/glfw3.h> or hardcode raw integers.
namespace ui_input {

inline constexpr int kMouseLeft   = 0;
inline constexpr int kMouseRight  = 1;
inline constexpr int kMouseMiddle = 2;

inline constexpr int kRelease = 0;
inline constexpr int kPress   = 1;
inline constexpr int kRepeat  = 2;

inline constexpr int kModShift   = 0x0001;
inline constexpr int kModControl = 0x0002;
inline constexpr int kModAlt     = 0x0004;
inline constexpr int kModSuper   = 0x0008;

inline constexpr int kKeySpace     = 32;
inline constexpr int kKeyA         = 65;
inline constexpr int kKeyC         = 67;
inline constexpr int kKeyF         = 70;
inline constexpr int kKeyV         = 86;
inline constexpr int kKeyX         = 88;
inline constexpr int kKeyY         = 89;
inline constexpr int kKeyZ         = 90;
inline constexpr int kKeyEscape    = 256;
inline constexpr int kKeyEnter     = 257;
inline constexpr int kKeyTab       = 258;
inline constexpr int kKeyBackspace = 259;
inline constexpr int kKeyDelete    = 261;
inline constexpr int kKeyRight     = 262;
inline constexpr int kKeyLeft      = 263;
inline constexpr int kKeyDown      = 264;
inline constexpr int kKeyUp        = 265;
inline constexpr int kKeyPageUp    = 266;
inline constexpr int kKeyPageDown  = 267;
inline constexpr int kKeyHome      = 268;
inline constexpr int kKeyEnd       = 269;
inline constexpr int kKeyKpEnter   = 335;

}  // namespace ui_input
