#define NOMINMAX

#include "memory.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace kx {
namespace {

bool isReadableProtect(DWORD protect) noexcept {
    if (protect & (PAGE_GUARD | PAGE_NOACCESS))
        return false;
    const DWORD base = protect & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE ||
           base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

bool getMainModulePe(std::uintptr_t& outBase, std::size_t& outSize) noexcept {
    const HMODULE mod = GetModuleHandleW(nullptr);
    if (!mod)
        return false;
    const auto base = reinterpret_cast<std::uintptr_t>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;
    outBase = base;
    outSize = nt->OptionalHeader.SizeOfImage;
    return outSize > 0;
}

std::size_t scanRange(
    std::uintptr_t begin,
    std::uintptr_t end,
    const char* pattern,
    const char* mask,
    std::size_t patLen,
    std::uintptr_t* hits,
    std::size_t maxHits) noexcept {
    if (patLen == 0 || begin >= end || maxHits == 0)
        return 0;

    std::size_t count = 0;
    std::uintptr_t cursor = begin;
    while (cursor < end && count < maxHits) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) == 0)
            break;

        const std::uintptr_t regionEnd = std::min(
            end, reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize);
        if (regionEnd <= cursor)
            break;

        if (mbi.State == MEM_COMMIT && isReadableProtect(mbi.Protect)) {
            const std::size_t regionSize = static_cast<std::size_t>(regionEnd - cursor);
            if (regionSize >= patLen) {
                const auto* data = reinterpret_cast<const char*>(cursor);
                const std::size_t limit = regionSize - patLen;
                const bool firstWild = mask[0] == '?';
                const char firstByte = pattern[0];

                for (std::size_t i = 0; i <= limit && count < maxHits; ++i) {
                    if (!firstWild && data[i] != firstByte)
                        continue;

                    bool match = true;
                    for (std::size_t j = 1; j < patLen; ++j) {
                        if (mask[j] != '?' && data[i + j] != pattern[j]) {
                            match = false;
                            break;
                        }
                    }
                    if (match)
                        hits[count++] = cursor + i;
                }
            }
        }

        cursor = regionEnd;
    }

    return count;
}

} // namespace

std::uintptr_t Memory::ScanMainModule(const char* pattern, const char* mask) const noexcept {
    std::uintptr_t base = 0;
    std::size_t size = 0;
    if (!pattern || !mask || !getMainModulePe(base, size))
        return 0;

    std::uintptr_t hit = 0;
    return scanRange(base, base + size, pattern, mask, std::strlen(mask), &hit, 1) == 1 ? hit : 0;
}

std::uintptr_t Memory::ScanCodeUnique(const char* pattern, const char* mask) const noexcept {
    std::uintptr_t base = 0;
    std::size_t size = 0;
    if (!pattern || !mask || !getMainModulePe(base, size))
        return 0;

    const std::size_t patLen = std::strlen(mask);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);

    std::uintptr_t hits[2]{};
    std::size_t total = 0;
    bool scannedCode = false;

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections && total < 2; ++i, ++section) {
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
            continue;
        scannedCode = true;
        const std::size_t secSize = std::max<std::size_t>(
            section->Misc.VirtualSize, section->SizeOfRawData);
        const std::uintptr_t secBegin = base + section->VirtualAddress;
        const std::uintptr_t secEnd = std::min(base + size, secBegin + secSize);
        total += scanRange(secBegin, secEnd, pattern, mask, patLen, hits + total, 2 - total);
    }

    if (!scannedCode)
        total = scanRange(base, base + size, pattern, mask, patLen, hits, 2);

    return total == 1 ? hits[0] : 0;
}

bool Memory::WriteFloatIfChanged(std::uintptr_t address, float value) const noexcept {
    float live = 0.0f;
    if (Read(address, live) && live == value)
        return true;
    return Write(address, value);
}

bool Memory::WriteProtected(std::uintptr_t address, const void* data, std::size_t size) const noexcept {
    if (!isUserAddress(address) || !data || size == 0)
        return false;

    void* const ptr = reinterpret_cast<void*>(address);
    DWORD oldProtect = 0;
    if (!VirtualProtect(ptr, size, PAGE_EXECUTE_READWRITE, &oldProtect))
        return false;

    bool ok = false;
    __try {
        std::memcpy(ptr, data, size);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }

    if (ok)
        FlushInstructionCache(GetCurrentProcess(), ptr, size);

    DWORD ignored = 0;
    VirtualProtect(ptr, size, oldProtect, &ignored);
    return ok;
}

bool Memory::SwapByte(std::uintptr_t address, std::uint8_t expectedFrom, std::uint8_t targetTo) const noexcept {
    std::uint8_t live = 0;
    if (!Read(address, live))
        return false;
    if (live == targetTo)
        return true;
    if (live != expectedFrom)
        return false;
    return WriteProtected(address, &targetTo, sizeof(targetTo));
}

} // namespace kx
