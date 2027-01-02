/*
 * Copyright (C) 2017 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "MediaCapabilities.h"

#include "CDM.h"
#include "DocumentPage.h"
#include "EventLoop.h"
#include "JSDOMConvertDictionary.h"
#include "JSDOMPromiseDeferred.h"
#include "JSMediaCapabilitiesDecodingInfo.h"
#include "JSMediaCapabilitiesEncodingInfo.h"
#include "Logging.h"
#include "MIMEType.h"
#include "MediaCapabilitiesDecodingInfo.h"
#include "MediaCapabilitiesEncodingInfo.h"
#include "MediaDecodingConfiguration.h"
#include "MediaEncodingConfiguration.h"
#include "MediaKeySystemRequest.h"
#include "NavigatorBase.h"
#include "PlatformMediaCapabilitiesLogging.h"
#include "PlatformMediaEngineConfigurationFactory.h"
#include "Settings.h"
#include "WebRTCProvider.h"
#include <JavaScriptCore/HeapCellInlines.h>
#include <wtf/Logger.h>
#include <wtf/SortedArrayMap.h>

namespace WebCore {

MediaCapabilities::MediaCapabilities(NavigatorBase& navigator)
    : m_navigator(navigator)
{
}

NavigatorBase* MediaCapabilities::navigator()
{
    return m_navigator.get();
}

static bool isValidMediaMIMEType(const std::optional<MIMEType>& mimeType)
{
    // A "bucket" MIME types is one whose container type does not uniquely specify a codec.
    // See: https://tools.ietf.org/html/rfc6381
    static constexpr SortedArraySet bucketMIMETypes { WTF::toArray<ComparableASCIILiteral>({
        "application/mp21"_s,
        "application/mp4"_s,
        "audio/3gpp"_s,
        "audio/3gpp2"_s,
        "audio/mp4"_s,
        "audio/ogg"_s,
        "audio/vnd.apple.mpegurl"_s,
        "audio/webm"_s,
        "video/3gpp"_s,
        "video/3gpp2"_s,
        "video/mp4"_s,
        "video/ogg"_s,
        "video/quicktime"_s,
        "video/vnd.apple.mpegurl"_s,
        "video/webm"_s,
    }) };

    // 2.1.4. MIME types
    // https://wicg.github.io/media-capabilities/#valid-media-mime-type
    // A valid media MIME type is a string that is a valid MIME type per [mimesniff]. If the MIME type does
    // not imply a codec, the string MUST also have one and only one parameter that is named codecs with a
    // value describing a single media codec. Otherwise, it MUST contain no parameters.
    if (!mimeType)
        return false;

    auto codecs = mimeType->codecs();

    // FIXME: The spec requires that the "codecs" parameter is the only parameter present.
    if (bucketMIMETypes.contains(mimeType->essence()))
        return codecs.size() == 1;
    return !codecs.size();
}

static bool isValidVideoMIMEType(const std::optional<MIMEType>& mimeType)
{
    // 2.1.4 MIME Types
    // https://wicg.github.io/media-capabilities/#valid-video-mime-type
    // A valid video MIME type is a string that is a valid media MIME type and for which the type per [RFC7231]
    // is either video or application.
    if (!isValidMediaMIMEType(mimeType))
        return false;

    auto& containerType = mimeType->essence();
    if (!containerType.startsWith("video/"_s) && !containerType.startsWith("application/"_s))
        return false;

    return true;
}

static bool isValidAudioMIMEType(const std::optional<MIMEType>& mimeType)
{
    // 2.1.4 MIME Types
    // https://wicg.github.io/media-capabilities/#valid-audio-mime-type
    // A valid audio MIME type is a string that is a valid media MIME type and for which the type per [RFC7231]
    // is either audio or application.
    if (!isValidMediaMIMEType(mimeType))
        return false;

    auto& containerType = mimeType->essence();
    if (!containerType.startsWith("audio/"_s) && !containerType.startsWith("application/"_s))
        return false;

    return true;
}

static bool isValidVideoConfiguration(const VideoConfiguration& configuration)
{
    // 2.1.5. VideoConfiguration
    // https://wicg.github.io/media-capabilities/#valid-video-configuration
    // 1. If configuration’s contentType is not a valid video MIME type, return false and abort these steps.
    if (!isValidVideoMIMEType(MIMEType::parse(configuration.contentType)))
        return false;

    // 2. If none of the following is true, return false and abort these steps:
    //   o. Applying the rules for parsing floating-point number values to configuration’s framerate
    //      results in a number that is finite and greater than 0.
    if (!std::isfinite(configuration.framerate) || configuration.framerate <= 0)
        return false;

    // 3. Return true.
    return true;
}

static bool isValidAudioConfiguration(const AudioConfiguration& configuration)
{
    // 2.1.6. AudioConfiguration
    // https://wicg.github.io/media-capabilities/#audioconfiguration
    // 1. If configuration’s contentType is not a valid audio MIME type, return false and abort these steps.
    if (!isValidAudioMIMEType(MIMEType::parse(configuration.contentType)))
        return false;

    // 2. Return true.
    return true;
}

static bool isValidMediaConfiguration(const MediaConfiguration& configuration)
{
    // 2.1.1. MediaConfiguration
    // https://wicg.github.io/media-capabilities/#mediaconfiguration
    // For a MediaConfiguration to be a valid MediaConfiguration, audio or video MUST be present.
    if (!configuration.video && !configuration.audio)
        return false;

    if (configuration.video && !isValidVideoConfiguration(configuration.video.value()))
        return false;

    if (configuration.audio && !isValidAudioConfiguration(configuration.audio.value()))
        return false;

    return true;
}

static void gatherDecodingInfo(Document& document, PlatformMediaDecodingConfiguration&& configuration, PlatformMediaEngineConfigurationFactory::DecodingConfigurationCallback&& callback)
{
    RELEASE_LOG_INFO(Media, "Gathering decoding MediaCapabilities");
    PlatformMediaEngineConfigurationFactory::DecodingConfigurationCallback decodingCallback = [callback = WTF::move(callback)](PlatformMediaCapabilitiesDecodingInfo&& result) mutable {
        RELEASE_LOG_INFO(Media, "Finished gathering decoding MediaCapabilities");
        callback(WTF::move(result));
    };

    if (!document.settings().mediaCapabilitiesExtensionsEnabled() && configuration.video)
        configuration.video.value().alphaChannel.reset();

    configuration.allowedMediaContainerTypes = document.settings().allowedMediaContainerTypes();
    configuration.allowedMediaCodecTypes = document.settings().allowedMediaCodecTypes();

#if ENABLE(VP9)
    configuration.canExposeVP9 = document.settings().vp9DecoderEnabled();
#endif

    RefPtr page = document.page();
    if (page)
        configuration.pageIdentifier = page->identifier();

#if ENABLE(WEB_RTC)
    if (configuration.type == PlatformMediaDecodingType::MediaStream) {
        if (page)
            page->webRTCProvider().createDecodingConfiguration(WTF::move(configuration), WTF::move(decodingCallback));
        return;
    }
#endif
    PlatformMediaEngineConfigurationFactory::createDecodingConfiguration(WTF::move(configuration), WTF::move(decodingCallback));
}

static void gatherEncodingInfo(Document& document, PlatformMediaEncodingConfiguration&& configuration, PlatformMediaEngineConfigurationFactory::EncodingConfigurationCallback&& callback)
{
    RELEASE_LOG_INFO(Media, "Gathering encoding MediaCapabilities");
    PlatformMediaEngineConfigurationFactory::EncodingConfigurationCallback encodingCallback = [callback = WTF::move(callback)](auto&& result) mutable {
        RELEASE_LOG_INFO(Media, "Finished gathering encoding MediaCapabilities");
        callback(WTF::move(result));
    };

#if ENABLE(WEB_RTC)
    if (configuration.type == PlatformMediaEncodingType::WebRTC) {
        if (RefPtr page = document.page())
            page->webRTCProvider().createEncodingConfiguration(WTF::move(configuration), WTF::move(encodingCallback));
        return;
    }
#else
    UNUSED_PARAM(document);
#endif
    PlatformMediaEngineConfigurationFactory::createEncodingConfiguration(WTF::move(configuration), WTF::move(encodingCallback));
}

#if ENABLE(ENCRYPTED_MEDIA)
/**
 * Runs the Check Encrypted Decoding Support algorithm, with the same request for permission as
 * navigator.requestMediaKeySystemAccess(): what it finds can be used to create MediaKeys too.
 * https://w3c.github.io/media-capabilities/#check-encrypted-decoding-support
 */
static void checkEncryptedDecodingSupport(Document& document, const MediaDecodingConfiguration& configuration, Ref<DeferredPromise>&& promise, Function<void(Document&, RefPtr<MediaKeySystemAccess>&&, Ref<DeferredPromise>&&)>&& callback)
{
    auto& keySystemConfiguration = *configuration.keySystemConfiguration;
    auto capabilities = [](const String& contentType, const auto& track) -> Vector<CDMMediaCapability> {
        return { { contentType, track ? track->robustness : emptyString(), track ? track->encryptionScheme : std::nullopt } };
    };
    MediaKeySystemConfiguration candidate;
    if (!keySystemConfiguration.initDataType.isEmpty())
        candidate.initDataTypes = { AtomString { keySystemConfiguration.initDataType } };
    candidate.distinctiveIdentifier = keySystemConfiguration.distinctiveIdentifier;
    candidate.persistentState = keySystemConfiguration.persistentState;
    candidate.sessionTypes = keySystemConfiguration.sessionTypes;
    if (configuration.audio)
        candidate.audioCapabilities = capabilities(configuration.audio->contentType, keySystemConfiguration.audio);
    if (configuration.video)
        candidate.videoCapabilities = capabilities(configuration.video->contentType, keySystemConfiguration.video);

    Ref request = MediaKeySystemRequest::create(document, keySystemConfiguration.keySystem, WTF::move(promise));
    request->setAllowCallback([keySystem = keySystemConfiguration.keySystem, candidate = WTF::move(candidate), weakDocument = WeakPtr { document }, callback = WTF::move(callback)](String&& mediaKeysHashSalt, RefPtr<DeferredPromise>&& promise) mutable {
        RefPtr document = weakDocument.get();
        if (!document || !promise) {
            if (promise)
                promise->reject(ExceptionCode::InvalidStateError);
            return;
        }
        Ref implementation = CDM::create(*document, keySystem, mediaKeysHashSalt);
        implementation->getSupportedConfiguration(WTF::move(candidate), [keySystem, implementation, weakDocument, promise = promise.releaseNonNull(), callback = WTF::move(callback)](std::optional<MediaKeySystemConfiguration> supported) mutable {
            RefPtr document = weakDocument.get();
            if (!document) {
                promise->reject(ExceptionCode::InvalidStateError);
                return;
            }
            RefPtr<MediaKeySystemAccess> access;
            if (supported)
                access = MediaKeySystemAccess::create(*document, keySystem, WTF::move(*supported), WTF::move(implementation));
            callback(*document, WTF::move(access), WTF::move(promise));
        });
    });
    request->start();
}
#endif

void MediaCapabilities::decodingInfo(ScriptExecutionContext& context, MediaDecodingConfiguration&& configuration, Ref<DeferredPromise>&& promise)
{
    // 2.4 Media Capabilities Interface
    // https://wicg.github.io/media-capabilities/#media-capabilities-interface

    // 1. If configuration is not a valid MediaConfiguration, return a Promise rejected with a TypeError.
    // 2. If configuration.video is present and is not a valid video configuration, return a Promise rejected with a TypeError.
    // 2.2.3 If configuration is of type MediaDecodingConfiguration, run the following substeps:
    // 2.2.3.1. If the user agent is able to decode the media represented by
    // configuration, set supported to true. Otherwise set it to false.
    // 2.2.3.2. If the user agent is able to decode the media represented by
    // configuration at a pace that allows a smooth playback, set smooth to
    // true. Otherwise set it to false.
    // 2.2.3.3. If the user agent is able to decode the media represented by
    // configuration in a power efficient manner, set powerEfficient to
    // true. Otherwise set it to false. The user agent SHOULD NOT take into
    // consideration the current power source in order to determine the
    // decoding power efficiency unless the device’s power source has side
    // effects such as enabling different decoding modules.
    // 3. If configuration.audio is present and is not a valid audio configuration, return a Promise rejected with a TypeError.
    if (!isValidMediaConfiguration(configuration)) {
        RELEASE_LOG_INFO(Media, "Invalid decoding media configuration");
        promise->reject(ExceptionCode::TypeError);
        return;
    }

    if (auto& keySystemConfiguration = configuration.keySystemConfiguration) {
        // A configuration for encrypted media is for files and Media Source, and describes no track that is not there.
        bool isValid = configuration.type == MediaDecodingType::File || configuration.type == MediaDecodingType::MediaSource;
#if ENABLE(ENCRYPTED_MEDIA)
        isValid = isValid && (!keySystemConfiguration->audio || configuration.audio) && (!keySystemConfiguration->video || configuration.video);
#endif
        if (!isValid) {
            promise->reject(ExceptionCode::TypeError);
            return;
        }
        RefPtr document = dynamicDowncast<Document>(context);
        if (!document) {
            promise->reject(ExceptionCode::InvalidStateError);
            return;
        }
        if (!context.isSecureContext()) {
            promise->reject(ExceptionCode::SecurityError);
            return;
        }

        bool isKeySystemSupported = false;
#if ENABLE(ENCRYPTED_MEDIA)
        isKeySystemSupported = document->settings().encryptedMediaAPIEnabled() && CDM::supportsKeySystem(keySystemConfiguration->keySystem);
#endif
#if PLATFORM(HAIKU)
        // Encrypted files are not supported.
        isKeySystemSupported = isKeySystemSupported && configuration.type == MediaDecodingType::MediaSource;
#endif
        if (!isKeySystemSupported) {
            promise->resolve<IDLDictionary<MediaCapabilitiesDecodingInfo>>({ { false, false, false }, WTF::move(configuration) });
            return;
        }

#if ENABLE(ENCRYPTED_MEDIA)
        auto copy = configuration;
        checkEncryptedDecodingSupport(*document, copy, WTF::move(promise), [configuration = WTF::move(configuration)](Document& document, RefPtr<MediaKeySystemAccess>&& access, Ref<DeferredPromise>&& promise) mutable {
            if (!access) {
                promise->resolve<IDLDictionary<MediaCapabilitiesDecodingInfo>>({ { false, false, false }, WTF::move(configuration) });
                return;
            }
            auto keySystemConfiguration = configuration.keySystemConfiguration;
            gatherDecodingInfo(document, toPlatform(WTF::move(configuration)), [keySystemConfiguration = WTF::move(keySystemConfiguration), access = WTF::move(access), promise = WTF::move(promise), document = Ref { document }](PlatformMediaCapabilitiesDecodingInfo&& platformInfo) mutable {
                auto info = fromPlatform(WTF::move(platformInfo));
                info.configuration.keySystemConfiguration = WTF::move(keySystemConfiguration);
                if (info.supported)
                    info.keySystemAccess = WTF::move(access);
                document->eventLoop().queueTask(TaskSource::MediaElement, [promise = WTF::move(promise), info = WTF::move(info)] mutable {
                    promise->resolve<IDLDictionary<MediaCapabilitiesDecodingInfo>>(WTF::move(info));
                });
            });
        });
        return;
#endif
    }

    // 4. Let p be a new promise.
    // 5. In parallel, run the create a MediaCapabilitiesInfo algorithm with configuration and resolve p with its result.
    // 6. Return p.

    PlatformMediaEngineConfigurationFactory::DecodingConfigurationCallback callback = [promise = WTF::move(promise), context = protect(context)](PlatformMediaCapabilitiesDecodingInfo&& info) mutable {
        protect(context->eventLoop())->queueTask(TaskSource::MediaElement, [promise = WTF::move(promise), info = WTF::move(info)] mutable {
            promise->resolve<IDLDictionary<MediaCapabilitiesDecodingInfo>>(fromPlatform(WTF::move(info)));
        });
    };

    if (RefPtr document = dynamicDowncast<Document>(context)) {
        gatherDecodingInfo(*document, toPlatform(WTF::move(configuration)), WTF::move(callback));
        return;
    }

    m_decodingTasks.add(++m_nextTaskIdentifier, WTF::move(callback));
    context.postTaskToResponsibleDocument([configuration = WTF::move(configuration).isolatedCopy(), contextIdentifier = context.identifier(), weakThis = WeakPtr { this }, taskIdentifier = m_nextTaskIdentifier](auto& document) mutable {
        gatherDecodingInfo(document, toPlatform(WTF::move(configuration)), [contextIdentifier, weakThis = WTF::move(weakThis), taskIdentifier](auto&& result) mutable {
            ScriptExecutionContext::postTaskTo(contextIdentifier, [weakThis = WTF::move(weakThis), taskIdentifier, result = WTF::move(result).isolatedCopy()](auto&) mutable {
                if (!weakThis)
                    return;
                if (auto callback = weakThis->m_decodingTasks.take(taskIdentifier))
                    callback(WTF::move(result));
            });
        });
    });
}

void MediaCapabilities::encodingInfo(ScriptExecutionContext& context, MediaEncodingConfiguration&& configuration, Ref<DeferredPromise>&& promise)
{
    // 2.4 Media Capabilities Interface
    // https://wicg.github.io/media-capabilities/#media-capabilities-interface

    // 1. If configuration is not a valid MediaConfiguration, return a Promise rejected with a TypeError.
    // 2. If configuration.video is present and is not a valid video configuration, return a Promise rejected with a TypeError.
    // 3. If configuration.audio is present and is not a valid audio configuration, return a Promise rejected with a TypeError.
    // 2.2.4. If configuration is of type MediaEncodingConfiguration, run the following substeps:
    // 2.2.4.1. If the user agent is able to encode the media
    // represented by configuration, set supported to true. Otherwise
    // set it to false.
    // 2.2.4.2. If the user agent is able to encode the media
    // represented by configuration at a pace that allows encoding
    // frames at the same pace as they are sent to the encoder, set
    // smooth to true. Otherwise set it to false.
    // 2.2.4.3. If the user agent is able to encode the media
    // represented by configuration in a power efficient manner, set
    // powerEfficient to true. Otherwise set it to false. The user agent
    // SHOULD NOT take into consideration the current power source in
    // order to determine the encoding power efficiency unless the
    // device’s power source has side effects such as enabling different
    // encoding modules.
    if (!isValidMediaConfiguration(configuration)) {
        RELEASE_LOG_INFO(Media, "Invalid encoding media configuration");
        promise->reject(ExceptionCode::TypeError);
        return;
    }

    // 4. Let p be a new promise.
    // 5. In parallel, run the create a MediaCapabilitiesInfo algorithm with configuration and resolve p with its result.
    // 6. Return p.

    PlatformMediaEngineConfigurationFactory::EncodingConfigurationCallback callback = [promise = WTF::move(promise), context = protect(context)](PlatformMediaCapabilitiesEncodingInfo&& info) mutable {
        protect(context->eventLoop())->queueTask(TaskSource::MediaElement, [promise = WTF::move(promise), info = WTF::move(info)] () mutable {
            promise->resolve<IDLDictionary<MediaCapabilitiesEncodingInfo>>(fromPlatform(WTF::move(info)));
        });
    };

    if (RefPtr document = dynamicDowncast<Document>(context)) {
        gatherEncodingInfo(*document, toPlatform(WTF::move(configuration)), WTF::move(callback));
        return;
    }

    m_encodingTasks.add(++m_nextTaskIdentifier, WTF::move(callback));
    context.postTaskToResponsibleDocument([configuration = WTF::move(configuration).isolatedCopy(), contextIdentifier = context.identifier(), weakThis = WeakPtr { this }, taskIdentifier = m_nextTaskIdentifier](auto& document) mutable {
        gatherEncodingInfo(document, toPlatform(WTF::move(configuration)), [contextIdentifier, weakThis = WTF::move(weakThis), taskIdentifier](auto&& result) mutable {
            ScriptExecutionContext::postTaskTo(contextIdentifier, [weakThis = WTF::move(weakThis), taskIdentifier, result = WTF::move(result).isolatedCopy()](auto&) mutable {
                if (!weakThis)
                    return;
                if (auto callback = weakThis->m_encodingTasks.take(taskIdentifier))
                    callback(WTF::move(result));
            });
        });
    });
}

}
