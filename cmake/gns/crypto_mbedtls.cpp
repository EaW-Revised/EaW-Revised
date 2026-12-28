// EAWR carried file for GameNetworkingSockets: its crypto interface (AES-GCM, SHA-256, MD5, HMAC-SHA256, HMAC-SHA1,
// random) on Mbed TLS, for builds that may link only system libraries (macOS). cmake/EawrGnsMbedTlsCrypto.cmake copies
// it into the fetched source as src/common/crypto_mbedtls.cpp. Curve25519 and Ed25519 stay on GNS's bundled donna code,
// as with the BCrypt backend; Ed25519's SHA-512 comes from Mbed TLS (ed25519-hash-mbedtls.h).
#include "crypto.h"

#ifdef VALVE_CRYPTO_MBEDTLS

#include <tier0/vprof.h>
#include <tier0/dbg.h>

#include "tier0/memdbgoff.h"
#include <mbedtls/gcm.h>
#include <mbedtls/md.h>
#include <stdlib.h>
#include <string.h>
#if !defined(__APPLE__)
#include <unistd.h>
#endif
#include "tier0/memdbgon.h"

namespace {
// The legacy (non-PSA) Mbed TLS primitives used here keep all state in the caller's context, so concurrent calls on
// different contexts need no lock.
void MbedDigest( mbedtls_md_type_t type, const void *pData, size_t cbData, unsigned char *pOut )
{
	const mbedtls_md_info_t *info = mbedtls_md_info_from_type( type );
	VerifyFatal( info != nullptr );
	VerifyFatal( mbedtls_md( info, static_cast<const unsigned char *>( pData ), cbData, pOut ) == 0 );
}

void MbedHMAC( mbedtls_md_type_t type, const uint8 *pubData, uint32 cubData, const uint8 *pubKey, uint32 cubKey, unsigned char *pOut )
{
	const mbedtls_md_info_t *info = mbedtls_md_info_from_type( type );
	VerifyFatal( info != nullptr );
	VerifyFatal( mbedtls_md_hmac( info, pubKey, cubKey, pubData, cubData, pOut ) == 0 );
}
}

void CCrypto::Init()
{
}

SymmetricCryptContextBase::SymmetricCryptContextBase()
	: m_ctx( nullptr ), m_cbIV( 0 ), m_cbTag( 0 )
{
}

void SymmetricCryptContextBase::Wipe()
{
	if ( m_ctx )
	{
		mbedtls_gcm_context *gcm = static_cast<mbedtls_gcm_context *>( m_ctx );
		mbedtls_gcm_free( gcm );
		free( gcm );
		m_ctx = nullptr;
	}
	m_cbIV = 0;
	m_cbTag = 0;
}

bool AES_GCM_CipherContext::InitCipher( const void *pKey, size_t cbKey, size_t cbIV, size_t cbTag, bool bEncrypt )
{
	(void)bEncrypt;
	Wipe();
	if ( ( cbKey != 16 && cbKey != 24 && cbKey != 32 ) || cbIV == 0 || cbTag < 4 || cbTag > 16 )
	{
		AssertMsg( false, "Unsupported AES-GCM key, IV or tag size" );
		return false;
	}
	mbedtls_gcm_context *gcm = static_cast<mbedtls_gcm_context *>( malloc( sizeof( mbedtls_gcm_context ) ) );
	if ( !gcm )
		return false;
	mbedtls_gcm_init( gcm );
	if ( mbedtls_gcm_setkey( gcm, MBEDTLS_CIPHER_ID_AES, static_cast<const unsigned char *>( pKey ), (unsigned int)( cbKey * 8 ) ) != 0 )
	{
		mbedtls_gcm_free( gcm );
		free( gcm );
		return false;
	}
	m_ctx = gcm;
	m_cbIV = (uint32)cbIV;
	m_cbTag = (uint32)cbTag;
	return true;
}

bool AES_GCM_EncryptContext::Encrypt(
	const void *pPlaintextData, size_t cbPlaintextData,
	const void *pIV,
	void *pEncryptedDataAndTag, uint32 *pcbEncryptedDataAndTag,
	const void *pAdditionalAuthenticationData, size_t cbAuthenticationData
) {
	mbedtls_gcm_context *gcm = static_cast<mbedtls_gcm_context *>( m_ctx );
	if ( !gcm )
	{
		AssertMsg( false, "Not initialized!" );
		*pcbEncryptedDataAndTag = 0;
		return false;
	}
	const size_t cbEncryptedTotal = cbPlaintextData + m_cbTag;
	if ( cbEncryptedTotal > *pcbEncryptedDataAndTag )
	{
		AssertMsg( false, "Buffer isn't big enough to hold encrypted data and tag" );
		*pcbEncryptedDataAndTag = 0;
		return false;
	}
	// A caller that ignores the result must not believe anything was encrypted.
	*pcbEncryptedDataAndTag = 0;
	const bool bHasAAD = cbAuthenticationData > 0 && pAdditionalAuthenticationData;
	Assert( bHasAAD || cbAuthenticationData == 0 );
	unsigned char *pOut = static_cast<unsigned char *>( pEncryptedDataAndTag );
	if ( mbedtls_gcm_crypt_and_tag( gcm, MBEDTLS_GCM_ENCRYPT, cbPlaintextData,
			static_cast<const unsigned char *>( pIV ), m_cbIV,
			bHasAAD ? static_cast<const unsigned char *>( pAdditionalAuthenticationData ) : nullptr, bHasAAD ? cbAuthenticationData : 0,
			static_cast<const unsigned char *>( pPlaintextData ), pOut, m_cbTag, pOut + cbPlaintextData ) != 0 )
		return false;
	*pcbEncryptedDataAndTag = (uint32)cbEncryptedTotal;
	return true;
}

bool AES_GCM_DecryptContext::Decrypt(
	const void *pEncryptedDataAndTag, size_t cbEncryptedDataAndTag,
	const void *pIV,
	void *pPlaintextData, uint32 *pcbPlaintextData,
	const void *pAdditionalAuthenticationData, size_t cbAuthenticationData
) {
	mbedtls_gcm_context *gcm = static_cast<mbedtls_gcm_context *>( m_ctx );
	if ( !gcm )
	{
		AssertMsg( false, "Not initialized!" );
		*pcbPlaintextData = 0;
		return false;
	}
	if ( cbEncryptedDataAndTag < m_cbTag )
	{
		*pcbPlaintextData = 0;
		return false;
	}
	const size_t cbPlaintext = cbEncryptedDataAndTag - m_cbTag;
	if ( cbPlaintext > *pcbPlaintextData )
	{
		AssertMsg( false, "Buffer might not be big enough to hold decrypted data" );
		*pcbPlaintextData = 0;
		return false;
	}
	const bool bHasAAD = cbAuthenticationData > 0 && pAdditionalAuthenticationData;
	Assert( bHasAAD || cbAuthenticationData == 0 );
	const unsigned char *pIn = static_cast<const unsigned char *>( pEncryptedDataAndTag );
	if ( mbedtls_gcm_auth_decrypt( gcm, cbPlaintext, static_cast<const unsigned char *>( pIV ), m_cbIV,
			bHasAAD ? static_cast<const unsigned char *>( pAdditionalAuthenticationData ) : nullptr, bHasAAD ? cbAuthenticationData : 0,
			pIn + cbPlaintext, m_cbTag, pIn, static_cast<unsigned char *>( pPlaintextData ) ) != 0 )
	{
		*pcbPlaintextData = 0;
		return false;
	}
	*pcbPlaintextData = (uint32)cbPlaintext;
	return true;
}

void CCrypto::GenerateRandomBlock( void *pvDest, int cubDest )
{
	VPROF_BUDGET( "CCrypto::GenerateRandomBlock", VPROF_BUDGETGROUP_ENCRYPTION );
	AssertFatal( cubDest >= 0 );
#if defined(__APPLE__)
	arc4random_buf( pvDest, (size_t)cubDest );
#else
	unsigned char *pOut = static_cast<unsigned char *>( pvDest );
	size_t cbLeft = (size_t)cubDest;
	while ( cbLeft > 0 )
	{
		const size_t cbChunk = cbLeft < 256 ? cbLeft : 256;
		VerifyFatal( getentropy( pOut, cbChunk ) == 0 );
		pOut += cbChunk;
		cbLeft -= cbChunk;
	}
#endif
}

void CCrypto::GenerateSHA256Digest( const void *pData, size_t cbData, SHA256Digest_t *pOutputDigest )
{
	VPROF_BUDGET( "CCrypto::GenerateSHA256Digest", VPROF_BUDGETGROUP_ENCRYPTION );
	Assert( pOutputDigest );
	MbedDigest( MBEDTLS_MD_SHA256, pData, cbData, *pOutputDigest );
}

void CCrypto::GenerateMD5Digest( const void *pData, size_t cbData, MD5Digest_t *pOutputDigest )
{
	VPROF_BUDGET( "CCrypto::GenerateMD5Digest", VPROF_BUDGETGROUP_ENCRYPTION );
	Assert( pOutputDigest );
	MbedDigest( MBEDTLS_MD_MD5, pData, cbData, *pOutputDigest );
}

void CCrypto::GenerateHMAC256( const uint8 *pubData, uint32 cubData, const uint8 *pubKey, uint32 cubKey, SHA256Digest_t *pOutputDigest )
{
	VPROF_BUDGET( "CCrypto::GenerateHMAC256", VPROF_BUDGETGROUP_ENCRYPTION );
	Assert( pubData );
	Assert( cubData > 0 );
	Assert( pubKey );
	Assert( cubKey > 0 );
	Assert( pOutputDigest );
	MbedHMAC( MBEDTLS_MD_SHA256, pubData, cubData, pubKey, cubKey, *pOutputDigest );
}

void CCrypto::GenerateHMAC( const uint8 *pubData, uint32 cubData, const uint8 *pubKey, uint32 cubKey, SHADigest_t *pOutputDigest )
{
	VPROF_BUDGET( "CCrypto::GenerateHMAC", VPROF_BUDGETGROUP_ENCRYPTION );
	Assert( pubData );
	Assert( cubData > 0 );
	Assert( pubKey );
	Assert( cubKey > 0 );
	Assert( pOutputDigest );
	MbedHMAC( MBEDTLS_MD_SHA1, pubData, cubData, pubKey, cubKey, *pOutputDigest );
}

#endif // VALVE_CRYPTO_MBEDTLS
