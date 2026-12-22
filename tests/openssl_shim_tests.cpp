// The OpenSSL calls pspdecrypt compiles against on macOS (scripts/openssl_shim), against published vectors.
#include <openssl/sha.h>
#ifdef __APPLE__
#include <openssl/des.h>
#endif
#include <algorithm>
#include <cstdio>
#include <string>

static std::string sha256(const std::string& text, size_t part) {
    SHA256_CTX context;
    unsigned char digest[32];
    SHA256_Init(&context);
    for (size_t at = 0; at < text.size(); at += part) SHA256_Update(&context, text.data() + at, std::min(part, text.size() - at));
    SHA256_Final(digest, &context);
    std::string out;
    for (const auto byte : digest) {
        char hex[3];
        std::snprintf(hex, sizeof(hex), "%02x", byte);
        out += hex;
    }
    return out;
}

int main() {
    // FIPS 180-4 examples: empty, one block, two blocks, one million bytes; whole and in uneven parts.
    const std::pair<std::string, const char*> vectors[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
        {std::string(1000000, 'a'), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"}};
    for (const auto& [text, expected] : vectors)
        for (const size_t part : {size_t(1) << 20, size_t(61)})
            if (sha256(text, part) != expected) return std::puts("SHA-256 mismatch"), 1;
#ifdef __APPLE__
    // OpenSSL's destest CBC vector, decrypted in place as pspdecrypt does.
    DES_cblock key{0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef}, iv{0x12, 0x34, 0x56, 0x78, 0x90, 0xab, 0xcd, 0xef};
    unsigned char data[24]{0xe5, 0xc7, 0xcd, 0xde, 0x87, 0x2b, 0xf2, 0x7c, 0x43, 0xe9, 0x34, 0x00,
                           0x8c, 0x38, 0x9c, 0x0f, 0x68, 0x37, 0x88, 0x49, 0x9a, 0x7c, 0x05, 0xf6};
    DES_key_schedule schedule;
    DES_set_key_unchecked(&key, &schedule);
    DES_cbc_encrypt(data, data, sizeof(data), &schedule, &iv, DES_DECRYPT);
    if (std::memcmp(data, "Now is the time for all ", sizeof(data))) return std::puts("DES mismatch"), 1;
#endif
    std::puts("PASS: OpenSSL shim");
}
