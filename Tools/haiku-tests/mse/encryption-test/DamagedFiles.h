/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#include "ContainerReaderHaiku.h"
#include <algorithm>
#include <cstdint>
#include <random>
#include <vector>

/**
 * @brief MP4 and WebM files as trees of boxes or elements, for fuzzing: nests, repeats, moves, removes and renames them, with the
 * sizes around them corrected, so that parsers get far enough to meet them. Then damages some bytes.
 */
class DamagedFiles {
public:
    using Bytes = std::vector<uint8_t>;

    DamagedFiles(const Bytes& file, bool isWebM)
        : m_isWebM(isWebM)
    {
        m_root.isContainer = true;
        parse(file.data(), file.size(), m_root);
    }

    Bytes make(uint32_t seed) const
    {
        std::mt19937 random(seed);
        Node root = m_root;
        for (int changes = random() % 4; changes; changes--)
            changeTree(root, random);
        Bytes data;
        for (auto& child : root.children)
            write(child, data);
        for (int changes = random() % 4; changes; changes--)
            changeBytes(data, random);
        return data;
    }

private:
    struct Node {
        uint32_t type { 0 };
        Bytes fields; // In front of the children, or all there is.
        bool isContainer { false };
        bool hasUnknownSize { false }; // WebM
        std::vector<Node> children;
        uint32_t nestType { 0 }; // This many of these around it.
        size_t nestCount { 0 };
        size_t originalSize { 0 }; // Of a "moof": the offsets in it count from its start to behind its end.
    };

    static constexpr auto code = [](const auto& type) { return WebCore::ContainerReaderHaiku::fourCC(type); };

    static constexpr uint32_t mp4Types[] = { code("moov"), code("trak"), code("mdia"), code("minf"), code("stbl"), code("moof"), code("traf"), code("mvex"), code("sinf"), code("schi"), code("stsd"), code("encv"),
        code("avc1"), code("enca"), code("mp4a"), code("av01"), code("free"), code("pssh"), code("frma"), code("schm"), code("tenc"), code("senc"), code("saiz"), code("saio"), code("sgpd"), code("sbgp"), code("tkhd"), code("trun"), code("tfhd"), code("trex") };
    static constexpr uint32_t webmTypes[] = { 0x1654AE6B, 0xAE, 0x6D80, 0x6240, 0x5035, 0x47E7, 0xE0, 0xE1, 0xA0, 0x1F43B675, 0x1549A966, 0xEC, 0x47E1, 0x47E2, 0x47E8, 0x5032, 0x5033, 0xA3 };

    bool isContainer(uint32_t type, size_t& fields) const
    {
        fields = 0;
        if (m_isWebM)
            return std::find(webmTypes, webmTypes + 11, type) != webmTypes + 11 || type == 0x18538067;
        if (type == code("stsd"))
            fields = 8;
        else if (type == code("encv") || type == code("avc1") || type == code("av01"))
            fields = 78;
        else if (type == code("enca") || type == code("mp4a"))
            fields = 28;
        return std::find(mp4Types, mp4Types + 16, type) != mp4Types + 16;
    }

    void parse(const uint8_t* data, size_t size, Node& parent) const
    {
        while (size >= 8 || (m_isWebM && size >= 2)) {
            Node node;
            size_t header = 8, body;
            if (m_isWebM) {
                size_t idLength = 1, sizeLength = 1;
                while (idLength < 4 && !(data[0] & 0x80 >> (idLength - 1)))
                    idLength++;
                for (size_t i = 0; i < idLength; i++)
                    node.type = node.type << 8 | data[i];
                while (sizeLength < 8 && !(data[idLength] & 0x80 >> (sizeLength - 1)))
                    sizeLength++;
                header = idLength + sizeLength;
                if (header > size)
                    return;
                uint64_t value = data[idLength] & (0xFF >> sizeLength);
                bool allOnes = value == uint64_t(0xFF >> sizeLength);
                for (size_t i = 1; i < sizeLength; i++) {
                    value = value << 8 | data[idLength + i];
                    allOnes = allOnes && data[idLength + i] == 0xFF;
                }
                node.hasUnknownSize = allOnes;
                body = allOnes ? size - header : std::min<uint64_t>(value, size - header);
            } else {
                uint32_t boxSize = uint32_t(data[0]) << 24 | data[1] << 16 | data[2] << 8 | data[3];
                node.type = uint32_t(data[4]) << 24 | data[5] << 16 | data[6] << 8 | data[7];
                if (boxSize < 8 || boxSize > size)
                    return;
                body = boxSize - 8;
            }
            node.originalSize = header + body;
            size_t fields;
            node.isContainer = isContainer(node.type, fields) && fields <= body;
            if (!node.isContainer)
                fields = body;
            node.fields.assign(data + header, data + header + fields);
            if (node.isContainer)
                parse(data + header + fields, body - fields, node);
            parent.children.push_back(std::move(node));
            data += header + body;
            size -= header + body;
        }
    }

    size_t headerSize(uint32_t type) const { return m_isWebM ? 8 + (type > 0xFFFFFF ? 4 : type > 0xFFFF ? 3 : type > 0xFF ? 2 : 1) : 8; }

    size_t sizeOf(const Node& node) const
    {
        size_t size = headerSize(node.type) + node.fields.size() + node.nestCount * headerSize(node.nestType);
        for (auto& child : node.children)
            size += sizeOf(child);
        return size;
    }

    void writeHeader(uint32_t type, uint64_t size, bool isUnknown, Bytes& out) const
    {
        if (!m_isWebM) {
            for (uint32_t value : { uint32_t(size), type }) {
                for (int shift = 24; shift >= 0; shift -= 8)
                    out.push_back(value >> shift);
            }
            return;
        }
        for (int shift = 24; shift >= 0; shift -= 8) {
            if (type >> shift)
                out.push_back(type >> shift);
        }
        out.push_back(1);
        size -= headerSize(type);
        for (int shift = 48; shift >= 0; shift -= 8)
            out.push_back(isUnknown ? 0xFF : size >> shift);
    }

    void write(const Node& node, Bytes& out, int64_t dataMoved = 0) const
    {
        size_t size = sizeOf(node);
        if (!m_isWebM && node.type == code("moof"))
            dataMoved = int64_t(size) - int64_t(node.originalSize);
        for (size_t i = 0; i < node.nestCount; i++, size -= headerSize(node.nestType))
            writeHeader(node.nestType, size, false, out);
        writeHeader(node.type, size, node.hasUnknownSize, out);
        const size_t fields = out.size();
        out.insert(out.end(), node.fields.begin(), node.fields.end());
        if (!m_isWebM && node.type == code("trun") && node.fields.size() >= 12 && node.fields[3] & 1) {
            uint32_t offset = 0;
            for (int i = 8; i < 12; i++)
                offset = offset << 8 | node.fields[i];
            offset += dataMoved;
            for (int i = 0; i < 4; i++)
                out[fields + 8 + i] = offset >> (24 - 8 * i);
        }
        for (auto& child : node.children)
            write(child, out, dataMoved);
    }

    static void collect(Node& node, std::vector<std::pair<Node*, size_t>>& all)
    {
        for (size_t i = 0; i < node.children.size(); i++)
            all.push_back({ &node, i });
        for (auto& child : node.children)
            collect(child, all);
    }

    uint32_t anyType(std::mt19937& random) const { return m_isWebM ? webmTypes[random() % std::size(webmTypes)] : mp4Types[random() % std::size(mp4Types)]; }

    void changeTree(Node& root, std::mt19937& random) const
    {
        std::vector<std::pair<Node*, size_t>> all;
        collect(root, all);
        if (all.empty())
            return;
        auto [parent, index] = all[random() % all.size()];
        Node& node = parent->children[index];
        switch (random() % 6) {
        case 0:
        case 1:
            node.nestType = random() % 3 ? node.type : anyType(random);
            node.nestCount = random() % 2 ? 1 + random() % 5 : 1 + random() % 20000;
            break;
        case 2: {
            Node copy = node;
            const size_t count = sizeOf(copy) > 2000 ? 1 : 1 + random() % 30;
            parent->children.insert(parent->children.begin() + index, count, copy);
            break;
        }
        case 3: {
            Node copy = node;
            auto [target, place] = all[random() % all.size()];
            target->children.insert(target->children.begin() + place, std::move(copy));
            break;
        }
        case 4:
            node.type = anyType(random);
            break;
        default:
            parent->children.erase(parent->children.begin() + index);
        }
    }

    void changeBytes(Bytes& data, std::mt19937& random) const
    {
        static constexpr uint8_t nasty[] = { 0, 1, 2, 7, 8, 9, 16, 17, 0x7F, 0x80, 0xFE, 0xFF };
        if (data.empty())
            return;
        const uint32_t type = anyType(random);
        Bytes mark;
        for (int shift = 24; shift >= 0; shift -= 8) {
            if (type >> shift || !m_isWebM)
                mark.push_back(type >> shift);
        }
        auto at = std::search(data.begin() + random() % data.size(), data.end(), mark.begin(), mark.end());
        if (at == data.end())
            at = std::search(data.begin(), data.end(), mark.begin(), mark.end());
        if (at == data.end())
            return;
        ptrdiff_t position = at - data.begin() - 4 + ptrdiff_t(random() % 48);
        for (int length = 1 + random() % 4; length && position >= 0 && position < ptrdiff_t(data.size()); length--)
            data[position++] = random() % 4 ? nasty[random() % sizeof(nasty)] : random();
    }

    const bool m_isWebM;
    Node m_root;
};
