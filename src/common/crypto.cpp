// C:\Users\tuan\Desktop\AeroDes\src\common\crypto.cpp
#include "common/crypto.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <cstring>

namespace aerodes {

namespace {

constexpr bool ntOk(NTSTATUS status) {
    return status >= 0;
}

} // namespace

bool randomBytes(uint8_t* out, size_t len) {
    if (!out || len == 0) {
        return false;
    }
    return ntOk(BCryptGenRandom(
        nullptr,
        out,
        static_cast<ULONG>(len),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool pbkdf2Sha256(
    std::string_view password,
    std::span<const uint8_t> salt,
    uint32_t iterations,
    Key256& outKey) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(
        &hAlg,
        BCRYPT_SHA256_ALGORITHM,
        nullptr,
        BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (!ntOk(st)) {
        return false;
    }

    st = BCryptDeriveKeyPBKDF2(
        hAlg,
        reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())),
        static_cast<ULONG>(password.size()),
        const_cast<PUCHAR>(salt.data()),
        static_cast<ULONG>(salt.size()),
        iterations,
        outKey.data(),
        static_cast<ULONG>(outKey.size()),
        0);

    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ntOk(st);
}

bool hmacSha256(
    std::span<const uint8_t> key,
    std::span<const uint8_t> data,
    Key256& outMac) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(
        &hAlg,
        BCRYPT_SHA256_ALGORITHM,
        nullptr,
        BCRYPT_ALG_HANDLE_HMAC_FLAG);
    if (!ntOk(st)) {
        return false;
    }

    DWORD hashObjSize = 0;
    DWORD cbResult = 0;
    st = BCryptGetProperty(
        hAlg,
        BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&hashObjSize),
        sizeof(hashObjSize),
        &cbResult,
        0);
    if (!ntOk(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }

    std::vector<uint8_t> hashObj(hashObjSize);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    st = BCryptCreateHash(
        hAlg,
        &hHash,
        hashObj.data(),
        hashObjSize,
        const_cast<PUCHAR>(key.data()),
        static_cast<ULONG>(key.size()),
        0);
    if (!ntOk(st)) {
        BCryptCloseAlgorithmProvider(hAlg, 0);
        return false;
    }

    if (!data.empty()) {
        st = BCryptHashData(
            hHash,
            const_cast<PUCHAR>(data.data()),
            static_cast<ULONG>(data.size()),
            0);
    }

    if (ntOk(st)) {
        st = BCryptFinishHash(hHash, outMac.data(), static_cast<ULONG>(outMac.size()), 0);
    }

    BCryptDestroyHash(hHash);
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ntOk(st);
}

bool constantTimeEqual(std::span<const uint8_t> a, std::span<const uint8_t> b) {
    if (a.size() != b.size()) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<uint8_t>(a[i] ^ b[i]);
    }
    return diff == 0;
}

bool deriveSessionKeys(
    const Key256& masterKey,
    std::span<const uint8_t, 32> serverNonce,
    std::span<const uint8_t, 32> clientNonce,
    Key256& outC2SKey,
    Key256& outS2CKey,
    Key256& outUdpKey) {
    auto deriveOne = [&](std::string_view label, Key256& out) -> bool {
        std::vector<uint8_t> buf;
        buf.reserve(64 + label.size());
        buf.insert(buf.end(), serverNonce.begin(), serverNonce.end());
        buf.insert(buf.end(), clientNonce.begin(), clientNonce.end());
        buf.insert(buf.end(), label.begin(), label.end());
        return hmacSha256(masterKey, buf, out);
    };

    return deriveOne("aerodes-c2s-v1", outC2SKey) &&
           deriveOne("aerodes-s2c-v1", outS2CKey) &&
           deriveOne("aerodes-udp-v1", outUdpKey);
}

AesGcmCipher::AesGcmCipher() = default;

AesGcmCipher::~AesGcmCipher() {
    reset();
}

void AesGcmCipher::reset() {
    if (keyHandle_) {
        BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(keyHandle_));
        keyHandle_ = nullptr;
    }
    if (algHandle_) {
        BCryptCloseAlgorithmProvider(static_cast<BCRYPT_ALG_HANDLE>(algHandle_), 0);
        algHandle_ = nullptr;
    }
    keyObject_.clear();
}

bool AesGcmCipher::init(const Key256& key) {
    reset();

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_AES_ALGORITHM, nullptr, 0);
    if (!ntOk(st)) {
        return false;
    }
    algHandle_ = hAlg;

    st = BCryptSetProperty(
        hAlg,
        BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
        static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_GCM)),
        0);
    if (!ntOk(st)) {
        reset();
        return false;
    }

    DWORD keyObjSize = 0;
    DWORD cbResult = 0;
    st = BCryptGetProperty(
        hAlg,
        BCRYPT_OBJECT_LENGTH,
        reinterpret_cast<PUCHAR>(&keyObjSize),
        sizeof(keyObjSize),
        &cbResult,
        0);
    if (!ntOk(st)) {
        reset();
        return false;
    }

    keyObject_.resize(keyObjSize);
    BCRYPT_KEY_HANDLE hKey = nullptr;
    st = BCryptGenerateSymmetricKey(
        hAlg,
        &hKey,
        keyObject_.data(),
        keyObjSize,
        const_cast<PUCHAR>(key.data()),
        static_cast<ULONG>(key.size()),
        0);
    if (!ntOk(st)) {
        reset();
        return false;
    }

    keyHandle_ = hKey;
    return true;
}

bool AesGcmCipher::encrypt(
    const Nonce96& nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> plaintext,
    std::vector<uint8_t>& outCiphertextWithTag) const {
    if (!keyHandle_) {
        return false;
    }

    outCiphertextWithTag.resize(plaintext.size() + 16);
    Tag128 tag{};

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = const_cast<PUCHAR>(nonce.data());
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag = tag.data();
    authInfo.cbTag = static_cast<ULONG>(tag.size());

    ULONG cbCipher = 0;
    NTSTATUS st = BCryptEncrypt(
        static_cast<BCRYPT_KEY_HANDLE>(keyHandle_),
        plaintext.empty() ? nullptr : const_cast<PUCHAR>(plaintext.data()),
        static_cast<ULONG>(plaintext.size()),
        &authInfo,
        nullptr,
        0,
        plaintext.empty() ? nullptr : outCiphertextWithTag.data(),
        static_cast<ULONG>(plaintext.size()),
        &cbCipher,
        0);
    if (!ntOk(st) || cbCipher != plaintext.size()) {
        outCiphertextWithTag.clear();
        return false;
    }

    std::memcpy(outCiphertextWithTag.data() + plaintext.size(), tag.data(), tag.size());
    return true;
}

bool AesGcmCipher::decrypt(
    const Nonce96& nonce,
    std::span<const uint8_t> aad,
    std::span<const uint8_t> ciphertextWithTag,
    std::vector<uint8_t>& outPlaintext) const {
    if (!keyHandle_ || ciphertextWithTag.size() < 16) {
        return false;
    }

    const size_t cipherLen = ciphertextWithTag.size() - 16;
    outPlaintext.resize(cipherLen);

    Tag128 tag{};
    std::memcpy(tag.data(), ciphertextWithTag.data() + cipherLen, 16);

    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO authInfo;
    BCRYPT_INIT_AUTH_MODE_INFO(authInfo);
    authInfo.pbNonce = const_cast<PUCHAR>(nonce.data());
    authInfo.cbNonce = static_cast<ULONG>(nonce.size());
    authInfo.pbAuthData = aad.empty() ? nullptr : const_cast<PUCHAR>(aad.data());
    authInfo.cbAuthData = static_cast<ULONG>(aad.size());
    authInfo.pbTag = tag.data();
    authInfo.cbTag = static_cast<ULONG>(tag.size());

    ULONG cbPlain = 0;
    NTSTATUS st = BCryptDecrypt(
        static_cast<BCRYPT_KEY_HANDLE>(keyHandle_),
        cipherLen == 0 ? nullptr : const_cast<PUCHAR>(ciphertextWithTag.data()),
        static_cast<ULONG>(cipherLen),
        &authInfo,
        nullptr,
        0,
        cipherLen == 0 ? nullptr : outPlaintext.data(),
        static_cast<ULONG>(cipherLen),
        &cbPlain,
        0);
    if (!ntOk(st) || cbPlain != cipherLen) {
        outPlaintext.clear();
        return false;
    }

    return true;
}

Nonce96 AesGcmCipher::makeNonce(uint32_t prefix, uint64_t counter) {
    Nonce96 n{};
    std::memcpy(n.data(), &prefix, 4);
    std::memcpy(n.data() + 4, &counter, 8);
    return n;
}

} // namespace aerodes
