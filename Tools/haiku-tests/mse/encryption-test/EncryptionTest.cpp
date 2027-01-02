/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Host test of the encryption part of WebCore::MediaSourceDemuxerHaiku (EncryptionReaderHaiku) and of ClearKeyDecryptorHaiku.
// See run.sh.
//
// EncryptionTest same CLEAR FILE [--encrypted N] [--clear N] [--keys N] [--init-data N]
//     FILE, demuxed and decrypted, has CLEAR's frames: the same bytes, times and sync flags, in one append and in small ones.
//     N: how many frames are encrypted or clear, how many keys they use, how many "encrypted" events there are.
// EncryptionTest decodes FILE BAD    For files without a clear counterpart: all decrypted frames but BAD decode without an error.
// EncryptionTest rejects FILE...     Appending fails with a message, in one piece and in small ones.
// EncryptionTest nested FILE...       Boxes nested without end: no more stack is used than a thread on Haiku has (256 KB).
// EncryptionTest units               The ciphers against AES block by block; WebM frame headers; refusals of the decryptor.
// EncryptionTest threads             Keys come and go while three threads decrypt (also built with ThreadSanitizer).
// EncryptionTest fuzz FILE...        Damaged files (DamagedFiles.h) on such a stack, for FUZZ_SECONDS (default 5), from FUZZ_SEED on; what
//                                    is accepted is decrypted.

#include "config.h"
#include "ClearKeyDecryptorHaiku.h"
#include "DamagedFiles.h"
#include "MediaSourceDemuxerHaiku.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <openssl/evp.h>
#include <pthread.h>
#include <random>
#include <set>
#include <string>
#include <thread>

extern "C" {
#include <libavcodec/avcodec.h>
}

using namespace WebCore;
using Demuxer = MediaSourceDemuxerHaiku;
using Bytes = std::vector<uint8_t>;
using Keys = std::vector<std::pair<Bytes, Bytes>>;

namespace {

int failures = 0;

bool check(bool condition, const std::string& what)
{
    if (!condition)
        printf("  FAIL: %s\n", what.c_str());
    failures += !condition;
    return condition;
}

Bytes read(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    Bytes data { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    if (data.empty()) {
        fprintf(stderr, "cannot read %s\n", path.c_str());
        exit(2);
    }
    return data;
}

Bytes fromHex(const char* text)
{
    Bytes result;
    for (; text[0] && text[1]; text += 2)
        result.push_back(static_cast<uint8_t>(std::stoi(std::string(text, 2), nullptr, 16)));
    return result;
}

Keys allKeys()
{
    // The fixtures' key and what Shaka Packager makes of it, one byte further for each period; then those of variants.py and the W3C's files.
    Keys keys;
    Bytes id = fromHex("00112233445566778899aabbccddeeff"), key = fromHex("0123456789abcdeffedcba9876543210");
    for (int i = 0; i < 8; i++) {
        keys.push_back({ id, key });
        std::rotate(id.begin(), id.begin() + 1, id.end());
        std::rotate(key.begin(), key.begin() + 1, key.end());
    }
    for (auto [id, key] : { std::pair { "b0b1b2b3b4b5b6b7b8b9babbbcbdbebf", "f0e1d2c3b4a5968778695a4b3c2d1e0f" },
        { "ad13f9ea2be698b875f504a8e3ccea64", "be7df8a3667a6a8fd564d0ed81339a95" }, { "558ee541b90ab2f3950d00ade3760d45", "91039263016da635770d57db92f98bd0" },
        { "13a75306d118917b47a6c1836442516f", "8aaad8c4dbdeaccdad2676a1ed38952e" }, { "ee73564ec8a890f078ef6871fa4be18b", "e44fe1457c5ebcd83eaddcd62caf5518" },
        { "8a0d85452105d415358fea8f68e6c191", "766fabc1683ff8ef4e760024c5238f10" }, { "fbb4b7f34abd3187344bcec45f966888", "2652c31df792d17b08a6fad37cb62560" } })
        keys.push_back({ fromHex(id), fromHex(key) });
    return keys;
}

struct Collector final : Demuxer::Client {
    std::vector<Demuxer::InitializationSegment> segments;
    std::vector<Demuxer::Sample> samples;
    std::vector<Demuxer::InitData> initData;
    bool isOrdered { true }; // Init data never comes before its initialization segment.

    void demuxerDidParseInitializationSegment(Demuxer::InitializationSegment&& segment) final { segments.push_back(std::move(segment)); }
    void demuxerDidParseSample(Demuxer::Sample&& sample) final { samples.push_back(std::move(sample)); }
    void demuxerDidParseInitData(Demuxer::InitData&& data) final
    {
        isOrdered = isOrdered && !segments.empty();
        initData.push_back(std::move(data));
    }
};

Demuxer::Container containerOf(const std::string& path)
{
    return path.ends_with(".webm") ? Demuxer::Container::WebM : Demuxer::Container::Mp4;
}

std::string demux(Demuxer::Container container, const Bytes& data, size_t piece, Collector& collector)
{
    Demuxer demuxer(container);
    for (size_t offset = 0; offset < data.size(); offset += piece) {
        if (!demuxer.append({ data.data() + offset, std::min(piece, data.size() - offset) }, collector))
            return demuxer.errorMessage().empty() ? "no message" : demuxer.errorMessage();
    }
    return { };
}

/** @brief The sample's packet, decrypted if need be; null if that did not work. */
SampleDecryptorHaiku::PacketPtr decrypted(ClearKeyDecryptorHaiku& decryptor, const Demuxer::Sample& sample)
{
    SampleDecryptorHaiku::PacketPtr packet(av_packet_clone(sample.packet.get())), result;
    if (!sample.encryption)
        return packet;
    const Bytes before(packet->data, packet->data + packet->size);
    decryptor.decrypt(std::move(packet), sample.encryption, [&](auto status, auto&& packet) {
        if (status == SampleDecryptorHaiku::Result::Decrypted)
            result = std::move(packet);
    });
    check(std::equal(before.begin(), before.end(), sample.packet->data), "the encrypted data is left as it was");
    return result;
}

void testSame(int argc, char** argv)
{
    ClearKeyDecryptorHaiku decryptor;
    decryptor.setKeys(allKeys());
    Collector clear;
    const Bytes file = read(argv[1]);
    check(demux(containerOf(argv[0]), read(argv[0]), SIZE_MAX / 2, clear).empty() && !clear.samples.empty(), "the clear file");
    // For a clear Opus track libavformat's parser says that each frame lasts 20 ms. For an encrypted one it is what the file says:
    // the distance to the next one is 21 at times, and the last one may be shorter.
    const bool isWebM = containerOf(argv[1]) == Demuxer::Container::WebM;
    for (size_t piece : { size_t(1) << 30, size_t(1000), size_t(7) }) {
        Collector result;
        auto error = demux(containerOf(argv[1]), file, piece, result);
        if (!check(error.empty(), "demuxing: " + error) || !check(result.samples.size() == clear.samples.size(), std::to_string(result.samples.size()) + " frames, expected " + std::to_string(clear.samples.size())))
            return;
        size_t encrypted = 0, different = 0, differentTimes = 0;
        std::set<Bytes> keys;
        for (size_t i = 0; i < result.samples.size(); i++) {
            auto& sample = result.samples[i];
            auto& expected = clear.samples[i];
            if (sample.encryption) {
                encrypted++;
                keys.insert(sample.encryption->keyID);
            }
            auto packet = decrypted(decryptor, sample);
            different += !packet || packet->size != expected.packet->size || memcmp(packet->data, expected.packet->data, packet->size);
            differentTimes += sample.presentationTime != expected.presentationTime || sample.decodeTime != expected.decodeTime || (std::abs(sample.duration - expected.duration) > isWebM && !(isWebM && i + 1 == result.samples.size())) || sample.isSync != expected.isSync
                || sample.timeBase.denominator != expected.timeBase.denominator || sample.width != expected.width;
        }
        check(!different, std::to_string(different) + " frames are not those of the clear file");
        check(!differentTimes, std::to_string(differentTimes) + " frames with other times or sync flags");
        check(result.isOrdered, "init data before its initialization segment");
        auto& a = *clear.samples[0].parameters;
        auto& b = *result.samples[0].parameters;
        check(a.codec_id == b.codec_id && a.extradata_size == b.extradata_size && !memcmp(a.extradata, b.extradata, a.extradata_size), "another decoder configuration");
        for (int i = 2; i + 1 < argc; i += 2) {
            const std::string option = argv[i];
            const size_t actual = option == "--encrypted" ? encrypted : option == "--clear" ? result.samples.size() - encrypted : option == "--keys" ? keys.size() : result.initData.size();
            check(actual == std::stoul(argv[i + 1]), option + ": " + std::to_string(actual) + ", expected " + argv[i + 1]);
        }
        if (piece == 7)
            printf("  %zu frames, %zu encrypted with %zu keys, %zu init data\n", result.samples.size(), encrypted, keys.size(), result.initData.size());
    }
}

void testDecodes(const char* path, size_t expectedBad)
{
    ClearKeyDecryptorHaiku decryptor;
    decryptor.setKeys(allKeys());
    Collector result;
    auto error = demux(containerOf(path), read(path), 1 << 30, result);
    if (!check(error.empty() && !result.samples.empty(), "demuxing: " + error))
        return;
    std::set<Bytes> keys;
    size_t decoded = 0, bad = 0, unencrypted = 0;
    AVCodecContext* context = nullptr;
    AVFrame* frame = av_frame_alloc();
    auto receive = [&] {
        while (!avcodec_receive_frame(context, frame)) {
            decoded++;
            bad += !!frame->decode_error_flags || frame->flags & AV_FRAME_FLAG_CORRUPT;
        }
    };
    for (auto& sample : result.samples) {
        if (!context) {
            context = avcodec_alloc_context3(avcodec_find_decoder(sample.parameters->codec_id));
            avcodec_parameters_to_context(context, sample.parameters.get());
            context->err_recognition = AV_EF_EXPLODE | AV_EF_CRCCHECK | AV_EF_BITSTREAM | AV_EF_BUFFER;
            context->thread_count = 1;
            avcodec_open2(context, nullptr, nullptr);
        }
        if (sample.encryption)
            keys.insert(sample.encryption->keyID);
        unencrypted += !sample.encryption;
        auto packet = decrypted(decryptor, sample);
        bad += !packet || avcodec_send_packet(context, packet.get()) < 0;
        receive();
    }
    avcodec_send_packet(context, nullptr);
    receive();
    av_frame_free(&frame);
    avcodec_free_context(&context);
    check(bad == expectedBad && decoded, std::to_string(bad) + " bad frames, " + std::to_string(decoded) + " decoded");
    printf("  %zu frames decoded, %zu were clear, %zu keys, %zu init data\n", decoded, unencrypted, keys.size(), result.initData.size());
}

void testRejects(const char* path)
{
    for (size_t piece : { size_t(1) << 30, size_t(1000) }) {
        Collector result;
        auto error = demux(containerOf(path), read(path), piece, result);
        check(!error.empty() && error != "no message", std::string(path) + " is accepted");
        if (piece == 1000)
            printf("  %s: %s\n", strrchr(path, '/') + 1, error.c_str());
    }
}

/** @brief One AES block, by OpenSSL's ECB. */
std::array<uint8_t, 16> block(const Bytes& key, const std::array<uint8_t, 16>& input, bool encrypt)
{
    std::array<uint8_t, 16> output;
    int size = 0;
    auto* context = EVP_CIPHER_CTX_new();
    EVP_CipherInit_ex(context, EVP_aes_128_ecb(), nullptr, key.data(), nullptr, encrypt);
    EVP_CIPHER_CTX_set_padding(context, 0);
    EVP_CipherUpdate(context, output.data(), &size, input.data(), 16);
    EVP_CIPHER_CTX_free(context);
    return output;
}

/** @brief What the specification says, block by block. */
Bytes encrypt(const Bytes& key, const SampleEncryptionHaiku& encryption, Bytes data)
{
    auto parts = encryption.subsamples;
    if (parts.empty())
        parts.push_back({ 0, static_cast<uint32_t>(data.size()) });
    size_t offset = 0, streamPosition = 0;
    auto counter = encryption.iv;
    std::array<uint8_t, 16> stream { };
    for (auto& part : parts) {
        offset += part.clear;
        if (encryption.scheme == SampleEncryptionHaiku::Scheme::Cenc) {
            for (size_t i = 0; i < part.encrypted; i++, streamPosition++) {
                if (!(streamPosition % 16)) {
                    stream = block(key, counter, true);
                    for (int j = 15; j >= 8 && !++counter[j]; j--) { }
                }
                data[offset + i] ^= stream[streamPosition % 16];
            }
        } else {
            auto previous = encryption.iv;
            const size_t period = encryption.cryptBlocks + encryption.skipBlocks;
            for (size_t i = 0; i < part.encrypted / 16; i++) {
                if (period && i % period >= encryption.cryptBlocks)
                    continue;
                std::array<uint8_t, 16> input;
                for (size_t j = 0; j < 16; j++)
                    input[j] = data[offset + i * 16 + j] ^ previous[j];
                previous = block(key, input, true);
                std::copy(previous.begin(), previous.end(), data.begin() + offset + i * 16);
            }
        }
        offset += part.encrypted;
    }
    return data;
}

SampleDecryptorHaiku::PacketPtr makePacket(const Bytes& data)
{
    SampleDecryptorHaiku::PacketPtr packet(av_packet_alloc());
    av_new_packet(packet.get(), static_cast<int>(data.size()));
    std::copy(data.begin(), data.end(), packet->data);
    return packet;
}

void testUnits()
{
    std::mt19937 random(7);
    const Keys keys = allKeys();
    ClearKeyDecryptorHaiku decryptor;
    decryptor.setKeys(keys);

    size_t wrong = 0;
    constexpr int count = 20000;
    for (int i = 0; i < count; i++) {
        auto encryption = std::make_shared<SampleEncryptionHaiku>();
        auto& [id, key] = keys[random() % keys.size()];
        encryption->keyID = id;
        if (random() % 2) {
            encryption->scheme = SampleEncryptionHaiku::Scheme::Cbcs;
            if (random() % 4) {
                encryption->cryptBlocks = 1 + random() % 10;
                encryption->skipBlocks = random() % 10;
            }
        }
        for (auto& byte : encryption->iv)
            byte = random();
        // The low half of the counter wraps within the frame.
        if (!(random() % 4)) {
            std::fill(encryption->iv.begin() + 8, encryption->iv.end(), 0xFF);
            encryption->iv[15] = 0xFF - random() % 8;
        }
        size_t size = 0;
        for (int part = random() % 6; part; part--) {
            encryption->subsamples.push_back({ uint32_t(random() % 40), uint32_t(random() % 2 ? random() % 300 : 16 * (random() % 20)) });
            size += encryption->subsamples.back().clear + encryption->subsamples.back().encrypted;
        }
        if (encryption->subsamples.empty())
            size = 1 + random() % 1000;
        if (!size)
            continue;
        Bytes clear(size);
        for (auto& byte : clear)
            byte = random();
        bool isSame = false;
        decryptor.decrypt(makePacket(encrypt(key, *encryption, clear)), encryption, [&](auto result, auto&& packet) {
            isSame = result == SampleDecryptorHaiku::Result::Decrypted && packet->size == int(size) && std::equal(clear.begin(), clear.end(), packet->data);
        });
        wrong += !isSame;
    }
    check(!wrong, std::to_string(wrong) + " of " + std::to_string(count) + " random frames are wrong");

    // Refusals give the packet back.
    auto resultOf = [&](ClearKeyDecryptorHaiku& decryptor, SampleEncryptionHaiku encryption, size_t size) {
        auto result = SampleDecryptorHaiku::Result::Decrypted;
        const Bytes data(size, 0x5A);
        decryptor.decrypt(makePacket(data), std::make_shared<const SampleEncryptionHaiku>(encryption), [&](auto status, auto&& packet) {
            result = status;
            if (status != SampleDecryptorHaiku::Result::Decrypted)
                check(packet && packet->size == int(size) && std::equal(data.begin(), data.end(), packet->data), "a refused packet comes back unchanged");
        });
        return result;
    };
    using Result = SampleDecryptorHaiku::Result;
    SampleEncryptionHaiku encryption;
    encryption.keyID = keys[0].first;
    check(resultOf(decryptor, encryption, 100) == Result::Decrypted, "a frame with a known key");
    encryption.subsamples = { { 50, 51 } };
    check(resultOf(decryptor, encryption, 100) == Result::Failed, "parts larger than the frame");
    encryption.subsamples = { { 50, 49 } };
    check(resultOf(decryptor, encryption, 100) == Result::Failed, "parts smaller than the frame");
    encryption.subsamples = { { 0xFFFFFFFF, 0xFFFFFFFF }, { 102, 0 } };
    check(resultOf(decryptor, encryption, 100) == Result::Failed, "parts whose sum would overflow 32 bits");
    encryption.subsamples = { };
    encryption.keyID.pop_back();
    check(resultOf(decryptor, encryption, 100) == Result::NoKey, "a key ID that is a byte short");
    ClearKeyDecryptorHaiku other;
    other.setKeys(Keys { { { 1 }, Bytes(15) }, { { 2 }, Bytes(17) }, { { 3 }, { } }, { { 4 }, Bytes(16) } });
    for (uint8_t id = 1; id <= 4; id++) {
        encryption.keyID = { id };
        check(resultOf(other, encryption, 100) == (id == 4 ? Result::Decrypted : Result::NoKey), "keys of another size than 16 bytes are not taken");
    }

    // WebM frame headers.
    const Bytes keyID { 1, 2, 3 }, iv { 1, 2, 3, 4, 5, 6, 7, 8 };
    auto webm = [&](Bytes start, size_t rest, const std::vector<std::pair<uint32_t, uint32_t>>& parts, int headerSize) {
        size_t size = 0;
        std::shared_ptr<const SampleEncryptionHaiku> encryption;
        start.insert(start.end(), rest, 0x55);
        auto error = EncryptionReaderHaiku::readWebMFrameHeader(start, keyID, size, encryption);
        if (headerSize < 0)
            return check(!error.empty(), "a WebM frame header that should be refused");
        bool isGood = error.empty() && size == size_t(headerSize) && bool(encryption) == (headerSize > 1);
        if (encryption) {
            isGood = isGood && encryption->keyID == keyID && std::equal(iv.begin(), iv.end(), encryption->iv.begin()) && encryption->fits(start.size() - size) && encryption->subsamples.size() == parts.size();
            for (size_t i = 0; isGood && i < parts.size(); i++)
                isGood = encryption->subsamples[i].clear == parts[i].first && encryption->subsamples[i].encrypted == parts[i].second;
        }
        return check(isGood, "WebM frame header: " + error);
    };
    auto header = [&](Bytes partitions) {
        Bytes result { 3 };
        result.insert(result.end(), iv.begin(), iv.end());
        result.insert(result.end(), partitions.begin(), partitions.end());
        return result;
    };
    webm({ 0 }, 10, { }, 1);
    webm({ 0x40 }, 10, { }, 1); // Reserved bits are to be ignored.
    webm({ 1, 1, 2, 3, 4, 5, 6, 7, 8 }, 10, { }, 9);
    webm(header({ 1, 0, 0, 0, 4 }), 10, { { 4, 6 } }, 14);
    webm(header({ 1, 0, 0, 0, 0 }), 10, { { 0, 10 } }, 14);
    webm(header({ 2, 0, 0, 0, 4, 0, 0, 0, 7 }), 10, { { 4, 3 }, { 3, 0 } }, 18);
    webm(header({ 3, 0, 0, 0, 4, 0, 0, 0, 7, 0, 0, 0, 10 }), 10, { { 4, 3 }, { 3, 0 } }, 22);
    webm({ }, 0, { }, -1);
    webm({ 0 }, 0, { }, -1);
    webm({ 0x80 }, 10, { }, -1);
    webm({ 2 }, 10, { }, -1);
    webm({ 1 }, 7, { }, -1);
    webm({ 1 }, 8, { }, -1);
    webm(header({ }), 0, { }, -1);
    webm(header({ 0 }), 10, { }, -1);
    webm(header({ 1, 0, 0, 0, 11 }), 10, { }, -1);
    webm(header({ 1, 0xFF, 0xFF, 0xFF, 0xFF }), 10, { }, -1);
    webm(header({ 2, 0, 0, 0, 7, 0, 0, 0, 4 }), 10, { }, -1);
    webm(header({ 255, 0, 0, 0, 7 }), 100, { }, -1);
    printf("  done\n");
}

struct CountingObserver final : SampleDecryptorHaiku::Observer {
    std::atomic<unsigned> count { 0 };
    void keysChanged() final { count++; }
};

void testThreads()
{
    const Keys keys = allKeys();
    ClearKeyDecryptorHaiku decryptor;
    auto observer = std::make_shared<CountingObserver>();
    auto gone = std::make_shared<CountingObserver>();
    decryptor.addObserver(observer);
    decryptor.addObserver(gone);
    gone.reset();
    auto encryption = std::make_shared<SampleEncryptionHaiku>();
    encryption->keyID = keys[0].first;
    const Bytes clear(5000, 0x33);
    const Bytes encrypted = encrypt(keys[0].second, *encryption, clear);
    std::atomic<bool> isDone { false };
    std::atomic<unsigned> good { 0 }, noKey { 0 }, bad { 0 };
    std::vector<std::thread> threads;
    for (int i = 0; i < 3; i++) {
        threads.emplace_back([&] {
            while (!isDone) {
                decryptor.decrypt(makePacket(encrypted), encryption, [&](auto result, auto&& packet) {
                    if (result == SampleDecryptorHaiku::Result::NoKey)
                        noKey++;
                    else if (result == SampleDecryptorHaiku::Result::Decrypted && std::equal(clear.begin(), clear.end(), packet->data))
                        good++;
                    else
                        bad++;
                });
            }
        });
    }
    for (int i = 0; i < 2000; i++) {
        decryptor.setKeys(i % 2 ? keys : Keys { });
        decryptor.addObserver(std::make_shared<CountingObserver>()); // Gone at once.
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    isDone = true;
    for (auto& thread : threads)
        thread.join();
    check(!bad && good && noKey && observer->count == 2000, "threads");
    printf("  %u decrypted, %u without a key, %u wrong, %u notifications\n", good.load(), noKey.load(), bad.load(), observer->count.load());
}

/** @brief Demuxes @a data with a stack as small as Haiku's default for a thread. @return the error message. */
std::string demuxOnSmallStack(Demuxer::Container container, const Bytes& data, size_t piece, Collector& collector)
{
    struct Arguments {
        Demuxer::Container container;
        const Bytes& data;
        size_t piece;
        Collector& collector;
        std::string error;
    } arguments { container, data, piece, collector, { } };
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 256 * 1024);
    pthread_t thread;
    auto run = [](void* argument) -> void* {
        auto& arguments = *static_cast<Arguments*>(argument);
        arguments.error = demux(arguments.container, arguments.data, arguments.piece, arguments.collector);
        return nullptr;
    };
    if (pthread_create(&thread, &attributes, run, &arguments))
        exit(2);
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attributes);
    return arguments.error;
}

void testNested(const char* path)
{
    // Whether it is accepted does not matter.
    const Bytes data = read(path);
    for (size_t piece : { size_t(1) << 30, size_t(100000) }) {
        Collector result;
        auto error = demuxOnSmallStack(containerOf(path), data, piece, result);
        if (piece == 100000)
            printf("  %s: %zu bytes, %zu frames %s\n", strrchr(path, '/') + 1, data.size(), result.samples.size(), error.c_str());
    }
}

void testFuzz(int argc, char** argv)
{
    const char* seconds = getenv("FUZZ_SECONDS");
    const double limit = seconds ? atof(seconds) : 5;
    std::vector<std::pair<Demuxer::Container, DamagedFiles>> files;
    for (int i = 0; i < argc; i++)
        files.emplace_back(containerOf(argv[i]), DamagedFiles(read(argv[i]), containerOf(argv[i]) == Demuxer::Container::WebM));
    ClearKeyDecryptorHaiku decryptor;
    decryptor.setKeys(allKeys());
    const char* firstSeed = getenv("FUZZ_SEED");
    uint32_t seed = firstSeed ? std::stoul(firstSeed) : std::random_device { }();
    printf("  first seed %u\n", seed);
    fflush(stdout);
    size_t runs = 0, rejected = 0, encrypted = 0, decryptedCount = 0;
    const auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < limit) {
        auto& [container, file] = files[seed % files.size()];
        const Bytes data = file.make(seed);
        Collector result;
        rejected += !demuxOnSmallStack(container, data, 1 + seed % 100003, result).empty();
        for (auto& sample : result.samples) {
            encrypted += !!sample.encryption;
            check(!sample.encryption || sample.encryption->fits(sample.packet->size), "a frame whose parts do not fit got through");
            decryptedCount += sample.encryption && decrypted(decryptor, sample);
        }
        runs++;
        seed++;
    }
    check(runs, "no runs");
    printf("  %zu damaged files, %zu rejected, %zu encrypted frames in the others, %zu of them decrypted\n", runs, rejected, encrypted, decryptedCount);
}

} // namespace

int main(int argc, char** argv)
{
    av_log_set_level(AV_LOG_QUIET);
    const std::string test = argc > 1 ? argv[1] : "";
    if (test == "same" && argc >= 4)
        testSame(argc - 2, argv + 2);
    else if (test == "decodes" && argc == 4)
        testDecodes(argv[2], std::stoul(argv[3]));
    else if (test == "rejects" && argc >= 3) {
        for (int i = 2; i < argc; i++)
            testRejects(argv[i]);
    } else if (test == "nested" && argc >= 3) {
        for (int i = 2; i < argc; i++)
            testNested(argv[i]);
    } else if (test == "units")
        testUnits();
    else if (test == "threads")
        testThreads();
    else if (test == "fuzz" && argc >= 3)
        testFuzz(argc - 2, argv + 2);
    else
        return 2;
    printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
