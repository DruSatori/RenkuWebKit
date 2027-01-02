/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#include "config.h"
#include "EncryptionReaderHaiku.h"

#if ENABLE(MEDIA_SOURCE)

#include <algorithm>
#include <utility>
#include <wtf/StdLibExtras.h>

namespace WebCore {

using namespace ContainerReaderHaiku;

namespace EncryptionReaderHaiku {

namespace {

constexpr size_t keyIDSize = 16;
constexpr uint32_t encv = fourCC("encv");
constexpr uint32_t enca = fourCC("enca");

/** @brief Reads fields of any size one after the other; ok() is false once one was missing. */
class ByteReader {
public:
    explicit ByteReader(std::span<const uint8_t> data)
        : m_data(data)
    {
    }

    std::span<const uint8_t> take(uint64_t size)
    {
        if (size > m_data.size()) {
            m_ok = false;
            m_data = { };
            return { };
        }
        auto result = m_data.first(size);
        m_data = m_data.subspan(size);
        return result;
    }

    uint8_t read8() { auto data = take(1); return data.empty() ? 0 : data[0]; }
    uint16_t read16() { auto data = take(2); return data.empty() ? 0 : data[0] << 8 | data[1]; }
    uint32_t read32() { auto data = take(4); return data.empty() ? 0 : readBigEndian32(data.data()); }
    uint64_t read64() { auto data = take(8); return data.empty() ? 0 : readBigEndian64(data.data()); }

    bool ok() const { return m_ok; }
    bool atEnd() const { return m_data.empty(); }

private:
    std::span<const uint8_t> m_data;
    bool m_ok { true };
};

/** @brief takeBox() for data that is changed: also gives the whole box. */
bool takeMutableBox(std::span<uint8_t>& remaining, uint32_t& type, std::span<uint8_t>& box, std::span<uint8_t>& payload)
{
    std::span<const uint8_t> rest = remaining;
    std::span<const uint8_t> contents;
    if (!takeBox(rest, type, contents))
        return false;
    box = remaining.first(remaining.size() - rest.size());
    payload = box.last(contents.size());
    remaining = remaining.last(rest.size());
    return true;
}

/** @brief Calls @a function(type, box, payload) for each box in @a container, until one is malformed or @a function returns an error. */
template<typename Function> std::string forEachBox(std::span<uint8_t> container, Function&& function)
{
    uint32_t type;
    std::span<uint8_t> box, payload;
    while (takeMutableBox(container, type, box, payload)) {
        if (std::string error = function(type, box, payload); !error.empty())
            return error;
    }
    return { };
}

void setType(std::span<uint8_t> box, uint32_t type)
{
    for (size_t i = 0; i < 4; i++)
        box[4 + i] = type >> (24 - 8 * i);
}

void hide(std::span<uint8_t> box, std::span<uint8_t> payload)
{
    setType(box, fourCC("free"));
    std::fill(payload.begin(), payload.end(), 0);
}

std::string typeName(uint32_t type)
{
    std::string name;
    for (int shift = 24; shift >= 0; shift -= 8) {
        char character = static_cast<char>(type >> shift);
        name += character >= ' ' && character <= '~' ? character : '?';
    }
    return name;
}

/** @brief The type of a box that has one behind version and flags: 'sgpd' and 'sbgp'. */
uint32_t groupingType(std::span<const uint8_t> payload)
{
    return payload.size() < 8 ? 0 : readBigEndian32(payload.data() + 4);
}

/** @brief Whether a 'saiz' or 'saio' box is about encryption: it says so, or does not say what else it is about. */
bool isEncryptionInformation(std::span<const uint8_t> payload)
{
    if (payload.size() < 8 || !(payload[3] & 1))
        return true;
    uint32_t type = readBigEndian32(payload.data() + 4);
    return type == fourCC("cenc") || type == fourCC("cbcs") || type == fourCC("cens") || type == fourCC("cbc1");
}

std::array<uint8_t, 16> paddedIV(std::span<const uint8_t> iv)
{
    std::array<uint8_t, 16> result { };
    std::copy(iv.begin(), iv.end(), result.begin());
    return result;
}

/** @brief The common fields of 'tenc' (behind version and flags) and 'seig'. */
std::string readProtection(ByteReader& reader, bool hasPattern, MP4Protection& protection)
{
    reader.read8(); // reserved
    uint8_t pattern = reader.read8();
    if (hasPattern) {
        protection.cryptBlocks = pattern >> 4;
        protection.skipBlocks = pattern & 0xF;
    }
    uint8_t isProtected = reader.read8();
    protection.ivSize = reader.read8();
    auto keyID = reader.take(keyIDSize);
    protection.keyID.assign(keyID.begin(), keyID.end());
    if (isProtected > 1)
        return "MP4 encryption of an unknown kind";
    protection.isProtected = isProtected;
    if (protection.ivSize && protection.ivSize != 8 && protection.ivSize != 16)
        return "MP4 encryption with an invalid IV size";
    if (protection.isProtected && !protection.ivSize) {
        uint8_t size = reader.read8();
        if (size != 8 && size != 16)
            return "MP4 encryption with an invalid constant IV size";
        protection.constantIV = paddedIV(reader.take(size));
    }
    if (!reader.ok())
        return "truncated MP4 encryption parameters";
    if (!protection.cryptBlocks && protection.skipBlocks)
        return "MP4 encryption with a pattern that encrypts nothing";
    return { };
}

std::string checkScheme(const MP4Protection& protection, SampleEncryptionHaiku::Scheme scheme)
{
    if (protection.isProtected && scheme == SampleEncryptionHaiku::Scheme::Cenc && (!protection.ivSize || protection.cryptBlocks))
        return "MP4 'cenc' encryption with a constant IV or a pattern";
    return { };
}

/** @brief Reads a 'sgpd' box with 'seig' entries. */
std::string readGroups(std::span<const uint8_t> payload, std::vector<MP4Protection>& groups)
{
    ByteReader reader(payload);
    uint32_t version = reader.read32() >> 24;
    reader.read32(); // grouping_type
    if (version > 1)
        return "MP4 \"sgpd\" box of an unknown version";
    uint32_t defaultLength = version ? reader.read32() : 0;
    uint32_t count = reader.read32();
    while (reader.ok() && count--) {
        MP4Protection group;
        std::string error;
        if (!version)
            error = readProtection(reader, true, group); // No lengths.
        else {
            ByteReader entry(reader.take(defaultLength ? defaultLength : reader.read32()));
            if (reader.ok())
                error = readProtection(entry, true, group);
        }
        if (!error.empty())
            return error;
        if (reader.ok())
            groups.push_back(WTF::move(group));
    }
    return reader.ok() ? "" : "truncated MP4 \"sgpd\" box";
}

/** @brief Sets @a destination to the payload of the box that may only be there once. */
bool setOnce(std::optional<std::span<const uint8_t>>& destination, std::span<const uint8_t> payload)
{
    if (destination)
        return false;
    destination = payload;
    return true;
}

/** @brief Reads the 'sinf' box of an encrypted sample entry. */
std::string readProtectionScheme(std::span<const uint8_t> sinf, uint32_t& originalFormat, MP4TrackEncryption::SampleEntry& entry)
{
    std::optional<std::span<const uint8_t>> frma, schm, schi, tenc;
    uint32_t type;
    std::span<const uint8_t> payload;
    while (!sinf.empty()) {
        if (!takeBox(sinf, type, payload))
            return "malformed box in an MP4 \"sinf\"";
        if ((type == fourCC("frma") && !setOnce(frma, payload)) || (type == fourCC("schm") && !setOnce(schm, payload)) || (type == fourCC("schi") && !setOnce(schi, payload)))
            return "MP4 \"sinf\" with a box that is there twice";
    }
    if (!frma || frma->size() != 4 || !schm || schm->size() < 8 || !schi)
        return "incomplete MP4 \"sinf\" box";
    auto rest = *schi;
    while (!rest.empty()) {
        if (!takeBox(rest, type, payload))
            return "malformed box in an MP4 \"schi\"";
        if (type == fourCC("tenc") && !setOnce(tenc, payload))
            return "MP4 \"schi\" with two \"tenc\" boxes";
    }
    if (!tenc)
        return "MP4 encryption without a \"tenc\" box";

    originalFormat = readBigEndian32(frma->data());
    if (!originalFormat || originalFormat == encv || originalFormat == enca)
        return "encrypted MP4 track of an unknown format";
    uint32_t scheme = readBigEndian32(schm->data() + 4);
    if (scheme == fourCC("cenc"))
        entry.scheme = SampleEncryptionHaiku::Scheme::Cenc;
    else if (scheme == fourCC("cbcs"))
        entry.scheme = SampleEncryptionHaiku::Scheme::Cbcs;
    else
        return "MP4 encryption scheme '" + typeName(scheme) + "' is not supported";
    ByteReader reader(*tenc);
    bool hasPattern = reader.read32() >> 24;
    if (auto error = readProtection(reader, hasPattern, entry.defaults); !error.empty())
        return error;
    return checkScheme(entry.defaults, entry.scheme);
}

/** @brief Reads the sample entries of a 'stsd' box. The encrypted ones get their original type and lose their 'sinf'. */
std::string readSampleEntries(std::span<uint8_t> stsd, MP4TrackEncryption& track)
{
    if (stsd.size() < 8)
        return { };
    uint32_t count = readBigEndian32(stsd.data() + 4);
    auto remaining = stsd.subspan(8);
    uint32_t type;
    std::span<uint8_t> box, payload;
    while (count-- && takeMutableBox(remaining, type, box, payload)) {
        MP4TrackEncryption::SampleEntry entry;
        if (type == encv || type == enca) {
            entry.isEncrypted = true;
            // The fields in front of the boxes. QuickTime has longer audio entries, whose version is not 0.
            const size_t fieldsSize = type == encv ? 78 : 28;
            if (payload.size() < fieldsSize || (type == enca && (payload[8] || payload[9])))
                return "malformed encrypted MP4 sample entry";
            std::span<uint8_t> sinf, sinfPayload;
            auto children = payload.subspan(fieldsSize);
            while (children.size() >= 8) {
                uint32_t childType;
                std::span<uint8_t> child, childPayload;
                if (!takeMutableBox(children, childType, child, childPayload))
                    return "malformed box in an encrypted MP4 sample entry";
                if (childType != fourCC("sinf"))
                    continue;
                if (!sinf.empty())
                    return "encrypted MP4 sample entry with two \"sinf\" boxes";
                sinf = child;
                sinfPayload = childPayload;
            }
            if (sinf.empty())
                return "encrypted MP4 sample entry without a \"sinf\" box";
            uint32_t originalFormat = 0;
            if (auto error = readProtectionScheme(sinfPayload, originalFormat, entry); !error.empty())
                return error;
            hide(sinf, sinfPayload);
            setType(box, originalFormat);
        }
        track.entries.push_back(WTF::move(entry));
    }
    return { };
}

/**
 * @brief Reads a 'trak' box, down to the sample entries in 'mdia', 'minf', 'stbl', in this order only: so the file does not decide
 * how deep this goes.
 *
 * Ends without an error where the boxes are malformed: that is libavformat's business. What is encrypted and was not reached
 * keeps its 'encv' or 'enca', which the demuxer refuses. Nothing here is an error for a track without encrypted sample entries.
 */
std::string readTrack(std::span<uint8_t> trak, MP4TrackEncryption& track)
{
    std::optional<std::span<const uint8_t>> groups;
    size_t groupBoxes = 0;
    size_t sampleEntryBoxes = 0;
    auto readSampleTable = [&](uint32_t type, auto, auto payload) {
        if (type == fourCC("stsd")) {
            sampleEntryBoxes++;
            return readSampleEntries(payload, track);
        }
        if (type == fourCC("sgpd") && groupingType(payload) == fourCC("seig")) {
            groupBoxes++;
            groups = payload;
        }
        return std::string { };
    };
    auto readMediaInformation = [&](uint32_t type, auto, auto payload) {
        return type == fourCC("stbl") ? forEachBox(payload, readSampleTable) : std::string { };
    };
    auto readMedia = [&](uint32_t type, auto, auto payload) {
        return type == fourCC("minf") ? forEachBox(payload, readMediaInformation) : std::string { };
    };
    auto error = forEachBox(trak, [&](uint32_t type, auto, auto payload) {
        if (type == fourCC("mdia"))
            return forEachBox(payload, readMedia);
        if (type == fourCC("tkhd")) {
            const size_t offset = !payload.empty() && payload[0] ? 20 : 12;
            if (payload.size() >= offset + 4)
                track.trackID = readBigEndian32(payload.data() + offset);
        }
        return std::string { };
    });
    if (!error.empty())
        return error;
    if (std::none_of(track.entries.begin(), track.entries.end(), [](auto& entry) { return entry.isEncrypted; })) {
        track.entries.clear();
        return { };
    }
    if (sampleEntryBoxes > 1)
        return "encrypted MP4 track with two \"stsd\" boxes";
    if (groupBoxes > 1)
        return "encrypted MP4 track with two \"sgpd\" boxes for encryption";
    return groups ? readGroups(*groups, track.groups) : std::string { };
}

/** @brief Whether the fields of a 'pssh' box fill it exactly, in one of the two versions there are. */
bool isInitDataBox(std::span<const uint8_t> payload)
{
    ByteReader reader(payload);
    uint32_t version = reader.read32() >> 24;
    reader.take(16); // SystemID
    if (version)
        reader.take(uint64_t(reader.read32()) * keyIDSize);
    reader.take(reader.read32());
    return version <= 1 && reader.ok() && reader.atEnd();
}

/**
 * @brief Reads and hides the 'pssh' boxes in a 'moov' or 'moof'. Those next to each other belong to one event.
 *
 * A malformed one is left out. That is not an error, as they can be in clear files too and nothing else depends on them.
 */
void takeInitData(std::span<uint8_t> container, std::vector<InitData>& initData)
{
    bool isAdjacent = false;
    forEachBox(container, [&](uint32_t type, auto box, auto payload) {
        if (type != fourCC("pssh")) {
            isAdjacent = false;
            return std::string { };
        }
        if (isInitDataBox(payload)) {
            if (!std::exchange(isAdjacent, true))
                initData.push_back({ "cenc", { } });
            initData.back().data.insert(initData.back().data.end(), box.begin(), box.end());
        }
        hide(box, payload);
        return std::string { };
    });
}

} // namespace

std::string readMP4InitializationSegment(std::span<uint8_t> segment, std::vector<MP4TrackEncryption>& tracks, std::vector<InitData>& initData)
{
    return forEachBox(segment, [&](uint32_t type, auto, auto moov) {
        if (type != fourCC("moov"))
            return std::string { };
        takeInitData(moov, initData);
        return forEachBox(moov, [&](uint32_t type, auto, auto trak) {
            if (type != fourCC("trak"))
                return std::string { };
            MP4TrackEncryption track;
            auto error = readTrack(trak, track);
            if (!track.entries.empty())
                tracks.push_back(WTF::move(track));
            return error;
        });
    });
}

void MP4TrackFragment::add(uint32_t type, std::span<const uint8_t> payload)
{
    bool isFirst = true;
    if (type == fourCC("senc"))
        isFirst = setOnce(m_senc, payload);
    else if (type == fourCC("saiz") && isEncryptionInformation(payload))
        isFirst = setOnce(m_saiz, payload);
    else if (type == fourCC("saio") && isEncryptionInformation(payload))
        isFirst = setOnce(m_saio, payload);
    else if (type == fourCC("sgpd") && groupingType(payload) == fourCC("seig"))
        isFirst = setOnce(m_sgpd, payload);
    else if (type == fourCC("sbgp") && groupingType(payload) == fourCC("seig"))
        isFirst = setOnce(m_sbgp, payload);
    else if (type == fourCC("csgp") && groupingType(payload) == fourCC("seig"))
        m_hasCompactGroups = true;
    m_hasDuplicate |= !isFirst;
}

std::string MP4TrackFragment::read(const MP4TrackEncryption& track, uint32_t sampleEntry, std::span<const uint8_t> unit, uint64_t base, std::span<TrackRun> runs) const
{
    if (!sampleEntry || sampleEntry > track.entries.size())
        return "MP4 fragment with an unknown sample entry";
    auto& entry = track.entries[sampleEntry - 1];
    if (!entry.isEncrypted)
        return { };
    if (m_hasDuplicate)
        return "MP4 \"traf\" with an encryption box that is there twice";
    if (m_hasCompactGroups)
        return "MP4 compact sample groups are not supported for encryption";

    uint64_t sampleCount = 0;
    for (auto& run : runs)
        sampleCount += run.count;

    // Which frames belong to which group.
    std::vector<MP4Protection> fragmentGroups;
    if (m_sgpd) {
        if (auto error = readGroups(*m_sgpd, fragmentGroups); !error.empty())
            return error;
    }
    ByteReader groupRuns(m_sbgp.value_or(std::span<const uint8_t> { }));
    uint32_t groupRunsLeft = 0;
    if (m_sbgp) {
        uint32_t version = groupRuns.read32() >> 24;
        groupRuns.read32(); // grouping_type
        if (version)
            groupRuns.read32(); // grouping_type_parameter
        groupRunsLeft = groupRuns.read32();
        if (version > 1 || !groupRuns.ok())
            return "malformed MP4 \"sbgp\" box";
    }
    uint32_t framesLeftInGroup = 0;
    const MP4Protection* groupProtection = &entry.defaults;
    auto nextProtection = [&] {
        while (!framesLeftInGroup) {
            if (!groupRunsLeft) {
                groupProtection = &entry.defaults; // For all that follow.
                return std::string { };
            }
            groupRunsLeft--;
            framesLeftInGroup = groupRuns.read32();
            uint32_t index = groupRuns.read32();
            constexpr uint32_t inFragment = 0x10000;
            auto& groups = index > inFragment ? fragmentGroups : track.groups;
            if (index > inFragment)
                index -= inFragment;
            if (!groupRuns.ok() || index > groups.size())
                return std::string("MP4 \"sbgp\" box with an unknown sample group");
            groupProtection = index ? &groups[index - 1] : &entry.defaults;
            if (auto error = checkScheme(*groupProtection, entry.scheme); !error.empty())
                return error;
        }
        framesLeftInGroup--;
        return std::string { };
    };

    // The IVs and subsamples: in "senc", or wherever "saiz" and "saio" say.
    ByteReader senc(m_senc.value_or(std::span<const uint8_t> { }));
    bool sencHasSubsamples = false;
    if (m_senc) {
        uint32_t flags = senc.read32();
        sencHasSubsamples = flags & 2;
        if (flags & ~2u || senc.read32() != sampleCount || !senc.ok())
            return "MP4 \"senc\" box that does not match the fragment";
    }
    ByteReader sizes(m_saiz.value_or(std::span<const uint8_t> { }));
    ByteReader offsets(m_saio.value_or(std::span<const uint8_t> { }));
    const bool useOffsets = !m_senc && m_saiz && m_saio;
    uint8_t defaultSize = 0;
    uint32_t sizesLeft = 0;
    uint32_t offsetCount = 0;
    bool hasLongOffsets = false;
    if (!m_senc && m_saiz.has_value() != m_saio.has_value())
        return "MP4 \"saiz\" or \"saio\" box without the other";
    if (useOffsets) {
        if (sizes.read32() & 1)
            sizes.read64(); // aux_info_type and its parameter
        defaultSize = sizes.read8();
        sizesLeft = sizes.read32();
        uint32_t flags = offsets.read32();
        hasLongOffsets = flags >> 24;
        if (flags & 1)
            offsets.read64();
        offsetCount = offsets.read32();
        if (!sizes.ok() || !offsets.ok() || sizesLeft > sampleCount || (offsetCount != 1 && offsetCount != runs.size()))
            return "MP4 \"saiz\" and \"saio\" boxes that do not match the fragment";
    }

    ByteReader auxiliary({ });
    std::shared_ptr<const SampleEncryptionHaiku> last;
    for (size_t runIndex = 0; runIndex < runs.size(); runIndex++) {
        auto& run = runs[runIndex];
        if (useOffsets && (!runIndex || offsetCount > 1)) {
            uint64_t offset = hasLongOffsets ? offsets.read64() : offsets.read32();
            if (!offsets.ok() || offset > unit.size() || base > unit.size() - offset)
                return "MP4 \"saio\" box that points outside of the fragment";
            auxiliary = ByteReader(unit.subspan(base + offset));
        }
        for (uint32_t i = 0; i < run.count; i++) {
            if (auto error = nextProtection(); !error.empty())
                return error;
            auto& protection = *groupProtection;

            std::span<const uint8_t> iv, subsamples;
            auto readInformation = [&](ByteReader& reader, bool hasSubsamples) {
                if (protection.isProtected)
                    iv = reader.take(protection.ivSize);
                if (hasSubsamples)
                    subsamples = reader.take(uint64_t(reader.read16()) * 6);
                return reader.ok();
            };
            if (m_senc) {
                if (!readInformation(senc, sencHasSubsamples))
                    return "truncated MP4 \"senc\" box";
            } else if (useOffsets && sizesLeft) {
                sizesLeft--;
                uint8_t size = defaultSize ? defaultSize : sizes.read8();
                ByteReader information(auxiliary.take(size));
                if (!sizes.ok() || !auxiliary.ok())
                    return "MP4 encryption information outside of the fragment";
                if (protection.isProtected && (!readInformation(information, size > protection.ivSize) || !information.atEnd()))
                    return "MP4 encryption information of the wrong size";
            }
            if (!protection.isProtected) {
                if (!run.encryption.empty())
                    run.encryption.push_back(nullptr);
                continue;
            }
            if (iv.size() != protection.ivSize)
                return "encrypted MP4 frame without an IV";

            // Frames that differ in nothing share it.
            if (!last || protection.ivSize || !subsamples.empty() || !last->subsamples.empty() || last->keyID != protection.keyID || last->iv != *protection.constantIV
                || last->cryptBlocks != protection.cryptBlocks || last->skipBlocks != protection.skipBlocks) {
                auto encryption = std::make_shared<SampleEncryptionHaiku>();
                encryption->scheme = entry.scheme;
                encryption->cryptBlocks = protection.cryptBlocks;
                encryption->skipBlocks = protection.skipBlocks;
                encryption->iv = protection.ivSize ? paddedIV(iv) : *protection.constantIV;
                encryption->keyID = protection.keyID;
                encryption->subsamples.reserve(subsamples.size() / 6);
                for (ByteReader reader(subsamples); !reader.atEnd();) {
                    uint32_t clear = reader.read16();
                    encryption->subsamples.push_back({ clear, reader.read32() });
                }
                last = WTF::move(encryption);
            }
            if (!last->fits(run.size(i)))
                return "MP4 frame whose encrypted and clear parts do not add up to its size";
            if (run.encryption.empty())
                run.encryption.resize(i); // Clear up to here.
            run.encryption.push_back(last);
        }
    }
    return { };
}

void hideMP4FragmentEncryption(std::span<uint8_t> unit, std::vector<InitData>& initData)
{
    forEachBox(unit, [&](uint32_t type, auto, auto moof) {
        if (type != fourCC("moof"))
            return std::string { };
        takeInitData(moof, initData);
        return forEachBox(moof, [&](uint32_t type, auto, auto traf) {
            if (type != fourCC("traf"))
                return std::string { };
            return forEachBox(traf, [&](uint32_t type, auto box, auto payload) {
                if (type == fourCC("senc")
                    || ((type == fourCC("saiz") || type == fourCC("saio")) && isEncryptionInformation(payload))
                    || ((type == fourCC("sgpd") || type == fourCC("sbgp") || type == fourCC("csgp")) && groupingType(payload) == fourCC("seig")))
                    hide(box, payload);
                return std::string { };
            });
        });
    });
}

// WebM

namespace {

constexpr uint32_t contentEncodingsID = 0x6D80;
constexpr uint32_t contentEncodingID = 0x6240;
constexpr uint32_t contentEncodingScopeID = 0x5032;
constexpr uint32_t contentEncodingTypeID = 0x5033;
constexpr uint32_t contentEncryptionID = 0x5035;
constexpr uint32_t contentEncAlgoID = 0x47E1;
constexpr uint32_t contentEncKeyIDID = 0x47E2;
constexpr uint32_t contentEncAESSettingsID = 0x47E7;
constexpr uint32_t aesSettingsCipherModeID = 0x47E8;

struct ContentEncoding {
    uint64_t scope { 1 };
    uint64_t type { 0 };
    uint64_t algorithm { 0 };
    uint64_t cipherMode { 1 };
    std::vector<uint8_t> keyID;
};

/** @brief Calls @a function(ID, body) for each child of an EBML element. @return false if it is malformed. */
template<typename Function> bool forEachElement(std::span<const uint8_t> data, Function&& function)
{
    while (!data.empty()) {
        EBMLElementHeader header;
        if (readEBMLElementHeader(data, header) != ReadStatus::Ok || header.sizeIsUnknown || header.size > data.size() - header.headerSize)
            return false;
        if (!function(header.id, data.subspan(header.headerSize, header.size)))
            return false;
        data = data.subspan(header.headerSize + header.size);
    }
    return true;
}

/** @brief The value of an EBML integer; of more than 8 bytes, which is invalid, the last 8. */
uint64_t readNumber(std::span<const uint8_t> body)
{
    uint64_t number = 0;
    for (auto byte : body)
        number = number << 8 | byte;
    return number;
}

/** @brief Reads a ContentEncoding, the ContentEncryption in it, and the ContentEncAESSettings in that. No deeper than that. */
bool readContentEncoding(std::span<const uint8_t> data, ContentEncoding& encoding)
{
    auto readSettings = [&](uint32_t id, std::span<const uint8_t> body) {
        if (id == aesSettingsCipherModeID)
            encoding.cipherMode = readNumber(body);
        return true;
    };
    auto readEncryption = [&](uint32_t id, std::span<const uint8_t> body) {
        if (id == contentEncAlgoID)
            encoding.algorithm = readNumber(body);
        else if (id == contentEncKeyIDID)
            encoding.keyID.assign(body.begin(), body.end());
        else if (id == contentEncAESSettingsID)
            return forEachElement(body, readSettings);
        return true;
    };
    return forEachElement(data, [&](uint32_t id, std::span<const uint8_t> body) {
        if (id == contentEncodingScopeID)
            encoding.scope = readNumber(body);
        else if (id == contentEncodingTypeID)
            encoding.type = readNumber(body);
        else if (id == contentEncryptionID)
            return forEachElement(body, readEncryption);
        return true;
    });
}

} // namespace

std::string readWebMTrackEntry(std::span<const uint8_t> trackEntry, std::vector<uint8_t>& keyID)
{
    size_t count = 0;
    ContentEncoding encryption;
    bool isEncrypted = false;
    bool isWellFormed = forEachElement(trackEntry, [&](uint32_t id, std::span<const uint8_t> body) {
        return id != contentEncodingsID || forEachElement(body, [&](uint32_t id, std::span<const uint8_t> body) {
            if (id != contentEncodingID)
                return true;
            count++;
            ContentEncoding encoding;
            bool isWellFormed = readContentEncoding(body, encoding);
            if (encoding.type == 1) {
                isEncrypted = true;
                encryption = WTF::move(encoding);
            }
            return isWellFormed;
        });
    });
    // Compression, and what is malformed in a clear track, is libavformat's business.
    if (!isEncrypted)
        return { };
    constexpr size_t longestKeyID = 64 * 1024; // InitDataRegistry's limit.
    if (!isWellFormed || count != 1 || encryption.scope != 1 || encryption.algorithm != 5 || encryption.cipherMode != 1 || encryption.keyID.empty() || encryption.keyID.size() > longestKeyID)
        return "WebM encryption of an unsupported kind";
    keyID = WTF::move(encryption.keyID);
    return { };
}

std::string readWebMFrameHeader(std::span<const uint8_t> block, const std::vector<uint8_t>& keyID, size_t& headerSize, std::shared_ptr<const SampleEncryptionHaiku>& encryption)
{
    constexpr uint8_t encryptedBit = 1;
    constexpr uint8_t partitionedBit = 2;
    constexpr uint8_t extensionBit = 0x80;
    ByteReader reader(block);
    uint8_t signal = reader.read8();
    if (!reader.ok() || signal & extensionBit || (signal & partitionedBit && !(signal & encryptedBit)))
        return "WebM block with an invalid signal byte";
    encryption = nullptr;
    headerSize = 1;
    if (signal & encryptedBit) {
        constexpr size_t ivSize = 8;
        auto result = std::make_shared<SampleEncryptionHaiku>();
        result->keyID = keyID;
        result->iv = paddedIV(reader.take(ivSize));
        headerSize += ivSize;
        if (signal & partitionedBit) {
            // Offsets in the frame at which clear and encrypted parts take turns; the first part is clear.
            size_t count = reader.read8();
            ByteReader partitions(reader.take(count * 4));
            headerSize += 1 + count * 4;
            if (!reader.ok() || !count)
                return "WebM block with invalid partitions";
            const uint64_t frameSize = block.size() - headerSize;
            uint64_t position = 0;
            for (size_t i = 0; i <= count; i++) {
                uint64_t end = i < count ? partitions.read32() : frameSize;
                if (end < position || end > frameSize)
                    return "WebM block with invalid partitions";
                if (i % 2)
                    result->subsamples.back().encrypted = end - position;
                else
                    result->subsamples.push_back({ static_cast<uint32_t>(end - position), 0 });
                position = end;
            }
        }
        encryption = WTF::move(result);
    }
    if (!reader.ok() || block.size() <= headerSize)
        return "WebM block without a frame";
    return { };
}

} // namespace EncryptionReaderHaiku
} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
