// The two DES calls pspdecrypt makes, over macOS's CommonCrypto: Apple ships no OpenSSL headers.
#pragma once
#include <CommonCrypto/CommonCryptor.h>
#include <cstdlib>
#include <cstring>

typedef unsigned char DES_cblock[8];
struct DES_key_schedule { DES_cblock key; };
enum { DES_DECRYPT = 0 };

inline void DES_set_key_unchecked(const DES_cblock* key, DES_key_schedule* schedule) {
    std::memcpy(schedule->key, *key, sizeof(schedule->key));
}

inline void DES_cbc_encrypt(const unsigned char* in, unsigned char* out, long size, DES_key_schedule* schedule, DES_cblock* iv, int) {
    size_t moved = 0;
    if (size & 7 || CCCrypt(kCCDecrypt, kCCAlgorithmDES, 0, schedule->key, sizeof(schedule->key), *iv, in, static_cast<size_t>(size),
                            out, static_cast<size_t>(size), &moved) != kCCSuccess)
        std::abort();
}
