// Host implementations of guest routines (addresses: tools/recomp.py INTRINSICS).
// All are cdecl: arguments start at esp+4, and the caller pops them.
// "C" locale semantics, as the game's CRT runs without setlocale.
#include "guest_mem.h"

#include <ctype.h>
#include <wchar.h>

#define A(i) M32(s.esp + 4u + 4u * (i))
#define P(i) ((char*)MWR_P(A(i)))
#define CP(i) ((const char*)MWR_P(A(i)))
#define R(v) (s.eax = (uint32_t)(v))
#define RP(v) (s.eax = (v) ? h2g(v) : 0u)   // a host pointer into guest memory back to its guest address

void mwr_i_memmove(MwrCpu& s) { memmove(P(0), CP(1), A(2)); R(A(0)); }
void mwr_i_memset(MwrCpu& s) { memset(P(0), (int)(A(1) & 0xff), A(2)); R(A(0)); }
void mwr_i_memcmp(MwrCpu& s) { int r = memcmp(CP(0), CP(1), A(2)); R(r < 0 ? -1 : r > 0 ? 1 : 0); }
void mwr_i_strlen(MwrCpu& s) { R(strlen(CP(0))); }
void mwr_i_strcpy(MwrCpu& s) { strcpy(P(0), CP(1)); R(A(0)); }
void mwr_i_strcat(MwrCpu& s) { strcat(P(0), CP(1)); R(A(0)); }
void mwr_i_strcmp(MwrCpu& s) { int r = strcmp(CP(0), CP(1)); R(r < 0 ? -1 : r > 0 ? 1 : 0); }
void mwr_i_strncmp(MwrCpu& s) { int r = strncmp(CP(0), CP(1), A(2)); R(r < 0 ? -1 : r > 0 ? 1 : 0); }
void mwr_i_strncpy(MwrCpu& s) { strncpy(P(0), CP(1), A(2)); R(A(0)); }
void mwr_i_strchr(MwrCpu& s) { const char* r = strchr(CP(0), (int)(A(1) & 0xff)); RP(r); }
void mwr_i_strrchr(MwrCpu& s) { const char* r = strrchr(CP(0), (int)(A(1) & 0xff)); RP(r); }
void mwr_i_strstr(MwrCpu& s) { const char* r = strstr(CP(0), CP(1)); RP(r); }
void mwr_i_strpbrk(MwrCpu& s) { const char* r = strpbrk(CP(0), CP(1)); RP(r); }
void mwr_i_wcslen(MwrCpu& s)
{
    const uint16_t* p = (const uint16_t*)MWR_P(A(0));
    uint32_t n = 0;
    while (p[n]) ++n;
    R(n);
}

namespace {
uint64_t archive_key(uint32_t entry)
{
    return (uint64_t(M32(entry + 4u)) << 32) | M32(entry);
}

void archive_sort(uint32_t* entries, int first, int last)
{
    // Keep the original first-pivot partition and its ordering of equal keys. Only recurse into
    // the smaller range so sorted or equal keys cannot grow the host stack linearly.
    while (first < last)
    {
        int left = first, right = last;
        const uint32_t pivot = entries[first];
        const uint64_t key = archive_key(pivot);
        while (left < right)
        {
            while (left < right && archive_key(entries[right]) >= key) --right;
            if (left < right) entries[left++] = entries[right];
            while (left < right && archive_key(entries[left]) <= key) ++left;
            if (left < right) entries[right--] = entries[left];
        }
        entries[left] = pivot;
        if (left - first < last - left)
        {
            archive_sort(entries, first, left - 1);
            first = left + 1;
        }
        else
        {
            archive_sort(entries, left + 1, last);
            last = left - 1;
        }
    }
}
} // namespace

void mwr_i_archive_sort(MwrCpu& s)
{
    archive_sort((uint32_t*)MWR_P(A(0)), (int32_t)A(1), (int32_t)A(2));
}
