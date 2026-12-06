#pragma once
// Host CPU feature checks for the crypto paths.

namespace p3fes {

bool cpu_has_aes();  // AES-NI
bool cpu_has_sha();  // SHA extensions

}  // namespace p3fes
