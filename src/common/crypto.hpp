// C:\Users\tuan\Desktop\AeroDes\src\common\crypto.hpp
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aerodes {

using Key256 = std::array<uint8_t, 32>;
using Nonce96 = std::array<uint8_t, 12>;
using Tag128 = std::array<uint8_t, 16>;

bool randomBytes(uint8_t* out, size_t len);

bool pbkdf2Sha256(
    std::string_view password,
    std::span<const uint8_t> salt,
    uint32_t iterations,
    Key256& outKey);

bool hmacSha256(
    std::span<const uint8_t> key,
    std::span<const uint8_t> data,
    Key256& outMac);

bool constantTimeEqual(std::span<const uint8_t> a, std::span<const uint8_t> b);

bool deriveSessionKeys(
    const Key256& masterKey,
    std::span<const uint8_t, 32> serverNonce,
    std::span<const uint8_t, 32> clientNonce,
    Key256& outC2SKey,
    Key256& outS2CKey,
    Key256& outUdpKey);

class AesGcmCipher {
public:
    AesGcmCipher();
    ~AesGcmCipher();

    AesGcmCipher(const AesGcmCipher&) = delete;
    AesGcmCipher& operator=(const AesGcmCipher&) = delete;

    bool init(const Key256& key);
    void reset();
    bool isInitialized() const { return keyHandle_ != nullptr; }

    bool encrypt(
        const Nonce96& nonce,
        std::span<const uint8_t> aad,
        std::span<const uint8_t> plaintext,
        std::vector<uint8_t>& outCiphertextWithTag) const;

    bool decrypt(
        const Nonce96& nonce,
        std::span<const uint8_t> aad,
        std::span<const uint8_t> ciphertextWithTag,
        std::vector<uint8_t>& outPlaintext) const;

    static Nonce96 makeNonce(uint32_t prefix, uint64_t counter);

private:
    void* algHandle_ = nullptr;
    void* keyHandle_ = nullptr;
    std::vector<uint8_t> keyObject_;
};

} // namespace aerodes
