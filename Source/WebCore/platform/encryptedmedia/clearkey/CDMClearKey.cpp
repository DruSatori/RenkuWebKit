/*
 * Copyright (C) 2016 Metrological Group B.V.
 * Copyright (C) 2016 Igalia S.L.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above
 *    copyright notice, this list of conditions and the following
 *    disclaimer in the documentation and/or other materials provided
 *    with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "CDMClearKey.h"

#include <wtf/text/TextStream.h>

#if ENABLE(ENCRYPTED_MEDIA)

#include "CDMKeySystemConfiguration.h"
#include "CDMMediaCapability.h"
#include "CDMRestrictions.h"
#include "CDMSessionType.h"
#include "CDMUtilities.h"
#include "ISOProtectionSystemSpecificHeaderBox.h"
#include "InitDataRegistry.h"
#include "Logging.h"
#include "MIMEType.h"
#include "SharedBuffer.h"
#include <algorithm>
#include <ranges>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <wtf/StdLibExtras.h>
#include <wtf/TZoneMallocInlines.h>
#include <wtf/text/Base64.h>
#include <wtf/text/StringToIntegerConversion.h>

namespace WebCore {

WTF_MAKE_TZONE_ALLOCATED_IMPL(CDMFactoryClearKey);
WTF_MAKE_TZONE_ALLOCATED_IMPL(CDMPrivateClearKey);
WTF_MAKE_TZONE_ALLOCATED_IMPL(CDMInstanceClearKey);

// https://w3c.github.io/encrypted-media/#clear-key-license-format
// A license is a JWK Set with at least one valid key. Others in it are ignored.
static std::optional<Vector<Ref<KeyHandle>>> parseLicenseFormat(const JSON::Object& root, CDMSessionType sessionType)
{
    // The "type" member is optional and defaults to "temporary". It has to be the type of the session.
    ASSERT_UNUSED(sessionType, sessionType == CDMSessionType::Temporary);
    if (root.find("type"_s) != root.end() && root.getString("type"_s) != "temporary"_s)
        return std::nullopt;

    auto keysArray = root.getArray("keys"_s);
    if (!keysArray)
        return std::nullopt;

    Vector<Ref<KeyHandle>> decodedKeys;
    for (auto& value : *keysArray) {
        auto keyObject = value->asObject();
        if (!keyObject || keyObject->getString("kty"_s) != "oct"_s)
            continue;

        auto keyID = base64URLDecode(keyObject->getString("kid"_s));
        auto keyValue = base64URLDecode(keyObject->getString("k"_s));
        if (!keyID || keyID->isEmpty() || !keyValue || keyValue->size() != ClearKey::KeySizeInBytes)
            continue;

        decodedKeys.append(KeyHandle::create(CDMInstanceSession::KeyStatus::Usable, WTF::move(*keyID), WTF::move(*keyValue)));
    }
    if (decodedKeys.isEmpty())
        return std::nullopt;
    return decodedKeys;
}

// https://www.w3.org/TR/eme-initdata-cenc/#common-system
// 4.1 Definition
// The SystemID is 1077efec-c0b2-4d02-ace3-3c1e52e2fb4b.
// The PSSH box format is as follows. It follows version 1 of the 'pssh' box as defined in [CENC].
// pssh = [
// 0x00, 0x00, 0x00, 0x4c, 0x70, 0x73, 0x73, 0x68, // BMFF box header (76 bytes, 'pssh')
// 0x01, 0x00, 0x00, 0x00,                         // Full box header (version = 1, flags = 0)
// 0x10, 0x77, 0xef, 0xec, 0xc0, 0xb2, 0x4d, 0x02, // SystemID
// 0xac, 0xe3, 0x3c, 0x1e, 0x52, 0xe2, 0xfb, 0x4b,
// 0x00, 0x00, 0x00, 0x02,                         // KidCount (2)
// 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, // First KID ("0123456789012345")
// 0x38, 0x39, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35,
// 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, // Second KID ("ABCDEFGHIJKLMNOP")
// 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f, 0x50,
// 0x00, 0x00, 0x00, 0x00,                         // Size of Data (0)
// ];

// The key IDs in the first 'pssh' box with the Common SystemID.
static CDMKeyIDs extractKeyIDsFromCencInitData(const SharedBuffer& initData)
{
    auto psshBoxes = InitDataRegistry::extractPsshBoxesFromCenc(initData);
    if (!psshBoxes)
        return { };

    for (auto& psshBox : *psshBoxes) {
        if (!psshBox || psshBox->systemID() != ClearKey::cencSystemId)
            continue;
        return WTF::map(psshBox->keyIDs(), [](auto& keyID) -> CDMKeyID {
            return SharedBuffer::create(std::span<const uint8_t> { keyID });
        });
    }
    return { };
}

static CDMKeyIDs extractKeyIDs(const String& initDataType, const SharedBuffer& initData)
{
    if (initDataType == InitDataRegistry::cencName())
        return extractKeyIDsFromCencInitData(initData);
    return InitDataRegistry::singleton().extractKeyIDs(initDataType, initData).value_or(CDMKeyIDs { });
}

// https://w3c.github.io/encrypted-media/#clear-key-request-format
static Ref<SharedBuffer> createLicenseRequest(const CDMKeyIDs& keyIDs)
{
    auto keyIDsArray = JSON::Array::create();
    for (auto& keyID : keyIDs)
        keyIDsArray->pushString(base64URLEncodeToString(keyID->makeContiguous()->span()));

    auto object = JSON::Object::create();
    object->setArray("kids"_s, WTF::move(keyIDsArray));
    object->setString("type"_s, "temporary"_s);
    return SharedBuffer::create(utf8Bytes(object->toJSONString()));
}

CDMFactoryClearKey& CDMFactoryClearKey::singleton()
{
    static NeverDestroyed<CDMFactoryClearKey> s_factory;
    return s_factory;
}

CDMFactoryClearKey::CDMFactoryClearKey() = default;
CDMFactoryClearKey::~CDMFactoryClearKey() = default;

std::unique_ptr<CDMPrivate> CDMFactoryClearKey::createCDM(const String& keySystem, const String& mediaKeysHashSalt, const CDMPrivateClient&)
{
    ASSERT_UNUSED(keySystem, supportsKeySystem(keySystem));
    UNUSED_PARAM(mediaKeysHashSalt);
    return makeUnique<CDMPrivateClearKey>();
}

bool CDMFactoryClearKey::supportsKeySystem(const String& keySystem)
{
    // `org.w3.clearkey` is the only supported key system. String comparison is case-sensitive.
    return keySystem == "org.w3.clearkey"_s;
}

CDMPrivateClearKey::CDMPrivateClearKey() = default;
CDMPrivateClearKey::~CDMPrivateClearKey() = default;

Vector<String> CDMPrivateClearKey::supportedInitDataTypes() const
{
    return {
        InitDataRegistry::keyidsName(),
        InitDataRegistry::cencName(),
        InitDataRegistry::webmName(),
    };
}

static bool supportsEncryptionScheme(const CDMMediaCapability& capability)
{
    // Content encrypted with 'cbcs' exists in ISO BMFF only. WebM defines AES-CTR alone.
    if (capability.encryptionScheme != CDMEncryptionScheme::cbcs)
        return true;
    auto type = MIMEType::parse(capability.contentType);
    return type && !type->essence().endsWith("/webm"_s);
}

bool CDMPrivateClearKey::supportsConfiguration(const CDMKeySystemConfiguration& configuration) const
{
    // There is no distinctive identifier, and no state is persisted.
    if (configuration.distinctiveIdentifier == CDMRequirement::Required || configuration.persistentState == CDMRequirement::Required)
        return false;

    return std::ranges::all_of(configuration.audioCapabilities, supportsEncryptionScheme)
        && std::ranges::all_of(configuration.videoCapabilities, supportsEncryptionScheme);
}

bool CDMPrivateClearKey::supportsConfigurationWithRestrictions(const CDMKeySystemConfiguration& configuration, const CDMRestrictions&) const
{
    // Nothing that restrictions are about is used.
    return supportsConfiguration(configuration);
}

bool CDMPrivateClearKey::supportsSessionTypeWithConfiguration(const CDMSessionType& sessionType, const CDMKeySystemConfiguration& configuration) const
{
    return sessionType == CDMSessionType::Temporary && supportsConfiguration(configuration);
}

Vector<String> CDMPrivateClearKey::supportedRobustnesses() const
{
    // Only empty `robustness` string is supported.
    return { emptyString() };
}

CDMRequirement CDMPrivateClearKey::distinctiveIdentifiersRequirement(const CDMKeySystemConfiguration&, const CDMRestrictions&) const
{
    return CDMRequirement::NotAllowed;
}

CDMRequirement CDMPrivateClearKey::persistentStateRequirement(const CDMKeySystemConfiguration&, const CDMRestrictions&) const
{
    return CDMRequirement::NotAllowed;
}

bool CDMPrivateClearKey::distinctiveIdentifiersAreUniquePerOriginAndClearable(const CDMKeySystemConfiguration&) const
{
    return false;
}

RefPtr<CDMInstance> CDMPrivateClearKey::createInstance()
{
    return adoptRef(new CDMInstanceClearKey);
}

void CDMPrivateClearKey::loadAndInitialize()
{
    // No-op.
}

bool CDMPrivateClearKey::supportsServerCertificates() const
{
    // Server certificates are not supported.
    return false;
}

bool CDMPrivateClearKey::supportsSessions() const
{
    // Sessions are supported.
    return true;
}

std::optional<CDMKeyStatus> CDMPrivateClearKey::statusForHDCPVersion(const String&) const
{
    // https://w3c.github.io/encrypted-media/#clear-key-capabilities
    // "Implementations should always resolve promise with 'usable'."
    return CDMKeyStatus::Usable;
}

bool CDMPrivateClearKey::supportsInitData(const String& initDataType, const SharedBuffer& initData) const
{
    return !extractKeyIDs(initDataType, initData).isEmpty();
}

RefPtr<SharedBuffer> CDMPrivateClearKey::sanitizeResponse(const SharedBuffer& response) const
{
    if (response.size() > ClearKey::MaximumLicenseSizeInBytes)
        return nullptr;

    // Validate the response buffer as an JSON object.
    if (!CDMUtilities::parseJSONObject(response))
        return nullptr;

    return response.makeContiguous();
}

std::optional<String> CDMPrivateClearKey::sanitizeSessionId(const String& sessionId) const
{
    // Validate the session ID string as an 32-bit integer.
    if (!parseInteger<uint32_t>(sessionId))
        return std::nullopt;
    return sessionId;
}

CDMInstanceClearKey::CDMInstanceClearKey() : CDMInstanceProxy("org.w3.clearkey"_s) { };
CDMInstanceClearKey::~CDMInstanceClearKey() = default;

void CDMInstanceClearKey::initializeWithConfiguration(const CDMKeySystemConfiguration&, AllowDistinctiveIdentifiers distinctiveIdentifiers, AllowPersistentState persistentState, SuccessCallback&& callback)
{
    SuccessValue succeeded = (distinctiveIdentifiers == AllowDistinctiveIdentifiers::No && persistentState == AllowPersistentState::No) ? CDMInstanceSuccessValue::Succeeded : CDMInstanceSuccessValue::Failed;
    callback(succeeded);
}

void CDMInstanceClearKey::setServerCertificate(Ref<SharedBuffer>&&, SuccessCallback&& callback)
{
    // Reject setting any server certificate.
    callback(CDMInstanceSuccessValue::Failed);
}

void CDMInstanceClearKey::setStorageDirectory(const String&)
{
}

const String& CDMInstanceClearKey::keySystem() const
{
    static const NeverDestroyed<String> s_keySystem { MAKE_STATIC_STRING_IMPL("org.w3.clearkey") };

    return s_keySystem;
}

RefPtr<CDMInstanceSession> CDMInstanceClearKey::createSession()
{
    return adoptRef(new CDMInstanceSessionClearKey(*this));
}

CDMInstanceSessionClearKey::~CDMInstanceSessionClearKey()
{
    // It may not have been closed: a page can just drop its MediaKeys.
    destroyKeys();
}

void CDMInstanceSessionClearKey::requestLicense(LicenseType, KeyGroupingStrategy, const String& initDataType, Ref<SharedBuffer>&& initData, LicenseCallback&& callback)
{
    // Unique in the browsing context, not only among the sessions of one MediaKeys object. Representable by a 32-bit integer.
    ASSERT(isMainThread());
    static uint32_t lastSessionID = 0;
    m_sessionID = String::number(++lastSessionID);

    callOnMainThread([sessionID = m_sessionID, callback = WTF::move(callback), request = createLicenseRequest(extractKeyIDs(initDataType, initData))] mutable {
        callback(WTF::move(request), sessionID, false, Succeeded);
    });
}

void CDMInstanceSessionClearKey::updateLicense(const String& sessionId, LicenseType licenseType, Ref<SharedBuffer>&& response, LicenseUpdateCallback&& callback)
{
#if LOG_DISABLED
    // We only use the sesion ID for debug logging. The verbose preprocessor checks are because
    // the Mac port has -Werror -Wunused-parameter.
    UNUSED_PARAM(sessionId);
#endif
    auto dispatchCallback =
        [weakThis = WeakPtr { *this }, &callback](bool sessionWasClosed, std::optional<KeyStatusVector>&& changedKeys, SuccessValue succeeded) {
            callOnMainThread(
                [weakThis = WeakPtr { *weakThis }, callback = WTF::move(callback), sessionWasClosed, changedKeys = WTF::move(changedKeys), succeeded] () mutable {
                    if (!weakThis)
                        return;

                    callback(sessionWasClosed, WTF::move(changedKeys), std::nullopt, std::nullopt, succeeded);
                });
        };

    RefPtr<JSON::Object> root = CDMUtilities::parseJSONObject(response);
    if (!root) {
        LOG_WITH_STREAM(EME, stream << "EME - ClearKey - session "_s << sessionId << " update payload was not valid JSON"_s);
        dispatchCallback(false, std::nullopt, SuccessValue::Failed);
        return;
    }

    RefPtr parentInstance = this->parentInstance();
    if (!parentInstance) {
        LOG_WITH_STREAM(EME, stream << "EME - ClearKey - session "_s << sessionId << " is in an invalid state"_s);
        dispatchCallback(false, std::nullopt, SuccessValue::Failed);
        return;
    }


    LOG_WITH_STREAM(EME, stream << "EME - ClearKey - updating license for session "_s << sessionId << " which currently contains "_s << m_keyStore.numKeys() << " keys"_s);

    if (auto decodedKeys = parseLicenseFormat(*root, licenseType)) {
        bool keysChanged = m_keyStore.addKeys(WTF::move(*decodedKeys));

        LOG_WITH_STREAM(EME, stream << "EME - ClearKey - session "_s << sessionId << " has "_s << m_keyStore.numKeys() << " keys after update()"_s);

        std::optional<KeyStatusVector> changedKeys;
        if (keysChanged) {
            LOG_WITH_STREAM(EME, stream << "EME - ClearKey - session "_s << sessionId << " has changed keys"_s);
            parentInstance->mergeKeysFrom(m_keyStore);
            changedKeys = m_keyStore.convertToJSKeyStatusVector();
        }

        dispatchCallback(false, WTF::move(changedKeys), SuccessValue::Succeeded);
        return;
    }

    LOG_WITH_STREAM(EME, stream << "EME - ClearKey - session "_s << sessionId << " update payload was an unrecognized format"_s);
    dispatchCallback(false, std::nullopt, SuccessValue::Failed);
}

void CDMInstanceSessionClearKey::loadSession(LicenseType, const String&, const String&, LoadSessionCallback&& callback)
{
    // Only temporary sessions are supported: there is never a stored one.
    callOnMainThread([callback = WTF::move(callback)] mutable {
        callback(std::nullopt, std::nullopt, std::nullopt, Failed, SessionLoadFailure::NoSessionData);
    });
}

void CDMInstanceSessionClearKey::destroyKeys()
{
    if (RefPtr parentInstance = this->parentInstance())
        parentInstance->unrefAllKeysFrom(m_keyStore);
    m_keyStore.clear();
}

void CDMInstanceSessionClearKey::closeSession(const String&, CloseSessionCallback&& callback)
{
    // All keys of a session that were not stored have to be destroyed when it is closed.
    destroyKeys();

    callOnMainThread([weakThis = WeakPtr { *this }, callback = WTF::move(callback)] mutable {
        if (!weakThis)
            return;

        callback();
    });
}

void CDMInstanceSessionClearKey::removeSessionData(const String&, LicenseType, RemoveSessionDataCallback&& callback)
{
    KeyStatusVector keyStatusVector = m_keyStore.allKeysAs(CDMInstanceSession::KeyStatus::Released);
    destroyKeys();

    // There is no message for a temporary session.
    callOnMainThread([weakThis = WeakPtr { *this }, callback = WTF::move(callback), keyStatusVector = WTF::move(keyStatusVector)] mutable {
        if (!weakThis)
            return;

        callback(WTF::move(keyStatusVector), nullptr, Succeeded);
    });
}

void CDMInstanceSessionClearKey::storeRecordOfKeyUsage(const String&)
{
}

CDMInstanceClearKey* CDMInstanceSessionClearKey::parentInstance() const
{
    return dynamicDowncast<CDMInstanceClearKey>(cdmInstanceProxy().get());
}

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA)
