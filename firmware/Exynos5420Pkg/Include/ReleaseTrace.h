// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef RELEASE_TRACE_H_
#define RELEASE_TRACE_H_
// Private, boot-services-only handoff. No new runtime or NVRAM state.
#define RELEASE_TRACE_GUID { 0x47d2276a, 0x782d, 0x49d1, {0xb2,0xd4,0x53,0xa9,0x0d,0xaa,0x4a,0x81} }
typedef struct {
  EFI_STATUS (EFIAPI *Start) (IN BOOLEAN Diagnostic);
} RELEASE_TRACE;
#endif
