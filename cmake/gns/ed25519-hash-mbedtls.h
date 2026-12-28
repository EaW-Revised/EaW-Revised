/* EAWR carried file for GameNetworkingSockets: the SHA-512 that ed25519-donna needs, from Mbed TLS. Copied into the
   fetched source by cmake/EawrGnsMbedTlsCrypto.cmake and selected with ED25519_HASH_MBEDTLS. */
#include <mbedtls/sha512.h>

typedef mbedtls_sha512_context ed25519_hash_context;

static void
ed25519_hash_init(ed25519_hash_context *ctx)
{
	mbedtls_sha512_init(ctx);
	mbedtls_sha512_starts(ctx, 0);
}

static void
ed25519_hash_update(ed25519_hash_context *ctx, const uint8_t *in, size_t inlen)
{
	mbedtls_sha512_update(ctx, in, inlen);
}

static void
ed25519_hash_final(ed25519_hash_context *ctx, uint8_t *hash)
{
	mbedtls_sha512_finish(ctx, hash);
	mbedtls_sha512_free(ctx);
}

static void
ed25519_hash(uint8_t *hash, const uint8_t *in, size_t inlen)
{
	mbedtls_sha512(in, inlen, hash, 0);
}
