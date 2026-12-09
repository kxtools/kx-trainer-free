#pragma once

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>

namespace kx {

inline std::string to_hex(std::uintptr_t address) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << address;
    return oss.str();
}

inline bool isUserAddress(std::uintptr_t address) noexcept {
    constexpr std::uintptr_t kMinUser = 0x10000;
    constexpr std::uintptr_t kMaxUser = 0x00007FFFFFFFFFFFULL;
    return address >= kMinUser && address <= kMaxUser;
}

class Memory {
public:
    template <typename T>
    bool Read(std::uintptr_t address, T& outValue) const noexcept;

    template <typename T>
    bool Write(std::uintptr_t address, const T& value) const noexcept;

    bool WriteFloatIfChanged(std::uintptr_t address, float value) const noexcept;
    bool WriteProtected(std::uintptr_t address, const void* data, std::size_t size) const noexcept;
    bool SwapByte(std::uintptr_t address, std::uint8_t expectedFrom, std::uint8_t targetTo) const noexcept;

    template <std::size_t N>
    std::uintptr_t ResolvePointerChain(std::uintptr_t baseAddress, const std::array<unsigned int, N>& offsets) const noexcept;

    std::uintptr_t ScanMainModule(const char* pattern, const char* mask) const noexcept;
    std::uintptr_t ScanCodeUnique(const char* pattern, const char* mask) const noexcept;
};

template <typename T>
bool Memory::Read(std::uintptr_t address, T& outValue) const noexcept {
    if (!isUserAddress(address) || address > UINTPTR_MAX - sizeof(T))
        return false;
    __try {
        outValue = *reinterpret_cast<const T*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <typename T>
bool Memory::Write(std::uintptr_t address, const T& value) const noexcept {
    if (!isUserAddress(address) || address > UINTPTR_MAX - sizeof(T))
        return false;
    __try {
        *reinterpret_cast<T*>(address) = value;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

template <std::size_t N>
std::uintptr_t Memory::ResolvePointerChain(std::uintptr_t baseAddress, const std::array<unsigned int, N>& offsets) const noexcept {
    std::uintptr_t currentAddress = baseAddress;
    for (std::size_t i = 0; i < N; ++i) {
        if (!Read(currentAddress, currentAddress) || !isUserAddress(currentAddress))
            return 0;
        currentAddress += offsets[i];
    }
    return currentAddress;
}

} // namespace kx
