#include "hack.h"
#include "config.h"
#include "constants.h"
#include "internal/app.h"
#include "log.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>

namespace kx {
namespace {

namespace C = Constants;
namespace P = Constants::Patterns;
namespace S = Constants::Settings;

template <std::size_t N>
std::uintptr_t resolve(const Memory& mem, std::uintptr_t base, const std::array<unsigned, N>& chain) {
    return mem.ResolvePointerChain(base, chain);
}

template <typename Fn>
void setFlag(bool& flag, bool enabled, Fn&& onDisable) {
    if (flag == enabled)
        return;
    flag = enabled;
    if (!enabled)
        onDisable();
}

void sleepInterruptible(int totalMs) {
    constexpr int kSliceMs = 50;
    for (int elapsed = 0; elapsed < totalMs && !App_IsStopping(); elapsed += kSliceMs)
        std::this_thread::sleep_for(std::chrono::milliseconds(kSliceMs));
}

} // namespace

Hack::~Hack() {
    restoreAll();
}

void Hack::fail(const char* message) {
    Log::add(std::string("ERROR: ") + message);
    throw std::runtime_error(message);
}

std::uintptr_t Hack::scanCodePatch(
    const char* label,
    const char* pattern,
    const char* mask,
    std::size_t patchOffset,
    std::uint8_t offByte,
    std::uint8_t onByte) {
    const std::uintptr_t hit = m_mem.ScanCodeUnique(pattern, mask);
    if (!hit)
        fail((std::string("Failed to find unique ") + label + " pattern.").c_str());

    const std::uintptr_t addr = hit + patchOffset;
    std::uint8_t live = 0;
    if (!m_mem.Read(addr, live) || (live != offByte && live != onByte))
        fail((std::string("Unexpected byte at ") + label + " patch site.").c_str());

    return addr;
}

void Hack::applyCodePatch(
    const char* label,
    std::uintptr_t addr,
    bool enabled,
    std::uint8_t offByte,
    std::uint8_t onByte) const {
    if (!addr)
        return;

    const std::uint8_t from = enabled ? offByte : onByte;
    const std::uint8_t to = enabled ? onByte : offByte;
    if (!m_mem.SwapByte(addr, from, to)) {
        Log::add(std::string("WARN: Failed to ") + (enabled ? "apply " : "restore ") +
                 label + " code patch.");
    }
}

bool Hack::initialize() {
    Log::add("INFO: Starting KX Trainer initialization...");
    try {
        scanBase();
        scanFeatures();

        if (Config::hasSavedPosition()) {
            const Config::Position pos = Config::savedPosition();
            if (std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z)) {
                m_xSaved = pos.x;
                m_ySaved = pos.y;
                m_zSaved = pos.z;
                m_positionSaved = true;
            }
        }

        Log::add("INFO: Initialization successful.");
        return true;
    } catch (const std::exception& e) {
        Log::add(std::string("ERROR: Initialization failed - ") + e.what());
        return false;
    }
}

void Hack::scanBase() {
    Log::add("INFO: Starting base address scan...");
    m_baseSlot = 0;

    std::uintptr_t slot = 0;
    for (int attempt = 1; attempt <= C::Scan::MAX_BASE_SCAN_ATTEMPTS && slot == 0 && !App_IsStopping(); ++attempt) {
        Log::add("INFO: Scanning for base pattern... (Attempt " + std::to_string(attempt) + "/" +
                 std::to_string(C::Scan::MAX_BASE_SCAN_ATTEMPTS) + ")");

        const std::uintptr_t match = m_mem.ScanMainModule(P::BASE, P::BASE_MASK);
        if (match > C::Scan::POINTER_LOCATION_OFFSET) {
            slot = match - C::Scan::POINTER_LOCATION_OFFSET;
            Log::add("INFO: Pattern matched. Pointer slot at " + to_hex(slot));
            break;
        }

        if (attempt < C::Scan::MAX_BASE_SCAN_ATTEMPTS)
            sleepInterruptible(C::Scan::BASE_SCAN_RETRY_DELAY_MS);
    }

    if (slot == 0)
        fail("Failed to find base address pattern after maximum attempts.");

    m_baseSlot = slot;

    std::uintptr_t value = 0;
    if (m_mem.Read(slot, value) && value > C::Scan::BASE_ADDRESS_MIN_VALUE) {
        Log::add("INFO: Character pointer ready at " + to_hex(slot) + " (Value: " + to_hex(value) + ")");
    } else {
        Log::add("WARN: Character pointer not ready yet - load into the game world for movement features.");
    }
}

void Hack::scanFeatures() {
    Log::add("INFO: Scanning for feature patterns...");
    m_fogAddr = scanCodePatch("Fog", P::FOG, P::FOG_MASK, 0x3, S::NO_FOG_OFF, S::NO_FOG_ON);
    m_objectClippingAddr = scanCodePatch(
        "Object Clipping", P::OBJECT_CLIPPING, P::OBJECT_CLIPPING_MASK, 0x0,
        S::OBJECT_CLIPPING_OFF, S::OBJECT_CLIPPING_ON);
    m_fullStrafeAddr = scanCodePatch(
        "Full Strafe", P::FULL_STRAFE, P::FULL_STRAFE_MASK, 0x2,
        S::FULL_STRAFE_OFF, S::FULL_STRAFE_ON);
    Log::add("INFO: Feature patterns found successfully.");
}

void Hack::refreshAddresses() {
    if (m_baseSlot == 0) {
        m_xAddr = m_yAddr = m_zAddr = 0;
        m_zHeight1Addr = m_zHeight2Addr = 0;
        m_gravityAddr = m_speedAddr = m_wallClimbAddr = 0;
        return;
    }

    m_xAddr = resolve(m_mem, m_baseSlot, C::Chains::X);
    m_yAddr = resolve(m_mem, m_baseSlot, C::Chains::Y);
    m_zAddr = resolve(m_mem, m_baseSlot, C::Chains::Z);
    m_zHeight1Addr = resolve(m_mem, m_baseSlot, C::Chains::ZHeight1);
    m_zHeight2Addr = resolve(m_mem, m_baseSlot, C::Chains::ZHeight2);
    m_gravityAddr = resolve(m_mem, m_baseSlot, C::Chains::Gravity);
    m_speedAddr = resolve(m_mem, m_baseSlot, C::Chains::Speed);
    m_wallClimbAddr = resolve(m_mem, m_baseSlot, C::Chains::WallClimb);
}

void Hack::tick() {
    refreshAddresses();

    if (m_invisibilityEnabled && m_zHeight1Addr)
        m_mem.WriteFloatIfChanged(m_zHeight1Addr, S::INVISIBILITY_ON);
    if (m_wallClimbEnabled && m_wallClimbAddr)
        m_mem.WriteFloatIfChanged(m_wallClimbAddr, S::WALLCLIMB_SPEED);
    if (m_clippingEnabled && m_zHeight2Addr)
        m_mem.WriteFloatIfChanged(m_zHeight2Addr, S::CLIPPING_ON);
    if (m_flyEnabled && m_gravityAddr)
        m_mem.WriteFloatIfChanged(m_gravityAddr, S::FLY_SPEED);
    if (m_superSprintEnabled && m_speedAddr)
        m_mem.WriteFloatIfChanged(m_speedAddr, S::SUPER_SPRINT_SPEED);
    else if (m_sprintEnabled && m_speedAddr)
        m_mem.WriteFloatIfChanged(m_speedAddr, S::SPRINT_SPEED);
}

void Hack::restoreAll() {
    refreshAddresses();
    setFog(false);
    setObjectClipping(false);
    setFullStrafe(false);
    setFly(false);
    setSuperSprint(false);
    setSprint(false);
    setWallClimb(false);
    setClipping(false);
    setInvisibility(false);
}

void Hack::setFog(bool enabled) {
    if (m_fogEnabled == enabled)
        return;
    m_fogEnabled = enabled;
    applyCodePatch("Fog", m_fogAddr, enabled, S::NO_FOG_OFF, S::NO_FOG_ON);
}

void Hack::setObjectClipping(bool enabled) {
    if (m_objectClippingEnabled == enabled)
        return;
    m_objectClippingEnabled = enabled;
    applyCodePatch("Object Clipping", m_objectClippingAddr, enabled, S::OBJECT_CLIPPING_OFF, S::OBJECT_CLIPPING_ON);
}

void Hack::setFullStrafe(bool enabled) {
    if (m_fullStrafeEnabled == enabled)
        return;
    m_fullStrafeEnabled = enabled;
    applyCodePatch("Full Strafe", m_fullStrafeAddr, enabled, S::FULL_STRAFE_OFF, S::FULL_STRAFE_ON);
}

void Hack::setSprint(bool enabled) {
    setFlag(m_sprintEnabled, enabled, [&] {
        if (m_speedAddr && !m_superSprintEnabled)
            m_mem.Write(m_speedAddr, S::NORMAL_SPEED);
    });
}

void Hack::setSuperSprint(bool enabled) {
    if (m_superSprintEnabled == enabled)
        return;

    if (enabled) {
        m_hasSavedSpeed = false;
        if (m_speedAddr && !m_sprintEnabled) {
            float speed = 0.f;
            if (m_mem.Read(m_speedAddr, speed) && std::isfinite(speed) &&
                speed >= S::NORMAL_SPEED - 0.1f && speed < S::SUPER_SPRINT_SPEED - 0.1f) {
                m_savedSpeed = speed;
                m_hasSavedSpeed = true;
            }
        }
    }

    m_superSprintEnabled = enabled;

    if (!enabled) {
        if (m_speedAddr) {
            const float restore = m_hasSavedSpeed ? m_savedSpeed : S::NORMAL_SPEED;
            m_mem.Write(m_speedAddr, m_sprintEnabled ? S::SPRINT_SPEED : restore);
        }
        m_hasSavedSpeed = false;
    }
}

void Hack::setInvisibility(bool enabled) {
    if (m_invisibilityEnabled == enabled)
        return;
    m_invisibilityEnabled = enabled;

    if (enabled || !m_zHeight1Addr)
        return;

    float live = 0.f;
    const bool sunk = m_mem.Read(m_zHeight1Addr, live) && std::isfinite(live) &&
                      live > S::INVISIBILITY_OFF + 0.05f;
    m_mem.Write(m_zHeight1Addr, S::INVISIBILITY_OFF);

    if (sunk && m_yAddr) {
        float y = 0.f;
        if (m_mem.Read(m_yAddr, y) && std::isfinite(y))
            m_mem.Write(m_yAddr, y + 3.f);
    }
}

void Hack::setWallClimb(bool enabled) {
    setFlag(m_wallClimbEnabled, enabled, [&] {
        if (m_wallClimbAddr)
            m_mem.Write(m_wallClimbAddr, S::WALLCLIMB_NORMAL_SPEED);
    });
}

void Hack::setClipping(bool enabled) {
    setFlag(m_clippingEnabled, enabled, [&] {
        if (m_zHeight2Addr)
            m_mem.Write(m_zHeight2Addr, S::CLIPPING_OFF);
    });
}

void Hack::setFly(bool enabled) {
    setFlag(m_flyEnabled, enabled, [&] {
        if (m_gravityAddr)
            m_mem.Write(m_gravityAddr, S::FLY_NORMAL_SPEED);
    });
}

bool Hack::readPosition(float& x, float& y, float& z) const {
    if (!m_xAddr || !m_yAddr || !m_zAddr)
        return false;
    return m_mem.Read(m_xAddr, x) && m_mem.Read(m_yAddr, y) && m_mem.Read(m_zAddr, z) &&
           std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

void Hack::writePosition(float x, float y, float z) const {
    if (!m_xAddr || !m_yAddr || !m_zAddr)
        return;
    m_mem.Write(m_xAddr, x);
    m_mem.Write(m_yAddr, y);
    m_mem.Write(m_zAddr, z);
}

void Hack::savePosition() {
    refreshAddresses();
    float x = 0.f, y = 0.f, z = 0.f;
    if (!readPosition(x, y, z)) {
        Log::add("WARN: Cannot save position yet - load into the game world first.");
        return;
    }

    m_xSaved = x;
    m_ySaved = y;
    m_zSaved = z;
    m_positionSaved = true;
    Config::setSavedPosition(x, y, z);
    Config::save();
    Log::add("INFO: Position saved.");
}

void Hack::loadPosition() {
    if (!m_positionSaved) {
        Log::add("WARN: No saved position yet.");
        return;
    }

    refreshAddresses();
    if (!m_xAddr || !m_yAddr || !m_zAddr) {
        Log::add("WARN: Cannot load position yet - load into the game world first.");
        return;
    }

    writePosition(m_xSaved, m_ySaved, m_zSaved);
    Log::add("INFO: Position loaded.");
}

} // namespace kx
