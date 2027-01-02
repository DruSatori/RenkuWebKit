/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "CDMProxyHaiku.h"

#if ENABLE(ENCRYPTED_MEDIA)

#include "CDMClearKey.h"
#include "CDMProxy.h"
#if ENABLE(MEDIA_SOURCE)
#include "ClearKeyDecryptorHaiku.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <wtf/NeverDestroyed.h>
#include <wtf/WallTime.h>

namespace WebCore {

#if ENABLE(MEDIA_SOURCE)

/**
 * @brief Hands the keys of the sessions to the decryptor.
 *
 * With WEBKIT_MEDIA_DEBUG=1 it logs how many there are, but not which.
 */
class CDMProxyClearKeyHaiku final : public CDMProxy {
public:
    static Ref<CDMProxyClearKeyHaiku> create() { return adoptRef(*new CDMProxyClearKeyHaiku); }

    ~CDMProxyClearKeyHaiku()
    {
        m_decryptor->setKeys({ }); // Decoders may still have it.
        log("gone"_s, 0);
    }

    std::shared_ptr<SampleDecryptorHaiku> decryptor() const { return m_decryptor; }

private:
    CDMProxyClearKeyHaiku()
    {
        static unsigned lastNumber = 0;
        m_number = ++lastNumber;
    }

    void log(ASCIILiteral what, size_t keys) const
    {
        static const bool isEnabled = [] {
            const char* value = getenv("WEBKIT_MEDIA_DEBUG");
            return value && *value && StringView::fromLatin1(value) != "0"_s;
        }();
        if (isEnabled)
            SAFE_FPRINTF(stderr, "[eme] %.1f MediaKeys %u: %s, %zu keys\n", WallTime::now().secondsSinceEpoch().seconds(), m_number, what, keys);
    }

    void keysChanged(const ReferenceAwareKeyStore& keyStore) final
    {
        std::vector<std::pair<std::vector<uint8_t>, std::vector<uint8_t>>> keys;
        for (auto& key : keyStore.values()) {
            auto& id = key->id();
            auto& value = std::get<Vector<uint8_t>>(key->value());
            keys.emplace_back(std::vector<uint8_t>(id.begin(), id.end()), std::vector<uint8_t>(value.begin(), value.end()));
        }
        m_decryptor->setKeys(keys);
        for (auto& key : keys)
            secureZeroSpan(std::span { key.second }); // As the decryptor does with its own. The page and the sessions keep theirs.
        log("changed"_s, keys.size());
    }

    unsigned m_number;
    const std::shared_ptr<ClearKeyDecryptorHaiku> m_decryptor { std::make_shared<ClearKeyDecryptorHaiku>() };
};

class CDMProxyFactoryHaiku final : public CDMProxyFactory {
private:
    RefPtr<CDMProxy> createCDMProxy(const String&) final { return CDMProxyClearKeyHaiku::create(); }
    bool supportsKeySystem(const String& keySystem) final { return CDMFactoryClearKey::singleton().supportsKeySystem(keySystem); }
};

std::shared_ptr<SampleDecryptorHaiku> sampleDecryptorFor(CDMInstance& instance)
{
    if (auto* clearKey = dynamicDowncast<CDMInstanceClearKey>(instance)) {
        if (RefPtr proxy = clearKey->proxy())
            return static_cast<CDMProxyClearKeyHaiku&>(*proxy).decryptor();
    }
    return nullptr;
}

#endif // ENABLE(MEDIA_SOURCE)

Vector<CDMProxyFactory*> CDMProxyFactory::platformRegisterFactories()
{
#if ENABLE(MEDIA_SOURCE)
    static NeverDestroyed<CDMProxyFactoryHaiku> factory;
    return { &factory.get() };
#else
    return { };
#endif
}

} // namespace WebCore

#endif // ENABLE(ENCRYPTED_MEDIA)
