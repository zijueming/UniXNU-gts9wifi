// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Probe 11 only. CYH4 port Stage 6 windows are raw 4 KiB APFS containers.
// Validate block zero against the manifest extent, independently of the
// authenticated root path. This is not a volume or policy verification.
static inline const char *checkApfsWindow (const uint8_t *block, uint64_t bytes)
{
  if (bytes < 4096 || (bytes & 4095)) return "APFS window alignment";
  if (le32 (block + 32) != 0x4253584eU) return "APFS NXSB magic";
  if (le32 (block + 36) != 4096 || le64 (block + 40) != bytes / 4096)
    return "APFS container geometry";
  // APFS Fletcher-64 excludes the checksum field itself.
  const uint64_t mod = 0xffffffffULL;
  uint64_t a = 0, b = 0;
  for (unsigned off = 8; off < 4096; off += 4) {
    a = (a + le32 (block + off)) % mod;
    b = (b + a) % mod;
  }
  const uint64_t lo = mod - ((a + b) % mod);
  const uint64_t hi = mod - ((a + lo) % mod);
  if (le64 (block) != ((hi << 32) | lo)) return "APFS NXSB checksum";
  return nullptr;
}
