#include <Hpak/HpakReader.h>
#include <cstdint>
#include <Hpak/Aes256Gcm.h>
#ifdef HE_HAVE_LZ4
#  include <lz4.h>
#endif
#ifdef HE_HAVE_ZSTD
#  include <zstd.h>
#endif
#include <Diagnostics/Log.h>
#include <algorithm>
#include <cstring>

struct HpakReader::Toc
{
    std::vector<EntryMeta> entries;
    uint64_t               hash = 0;   // FileHeader::tocHash it was validated against
    uint32_t               version = Hpak::k_version; // FileHeader::version: which hash it uses
};

bool HpakReader::openShared(const std::string& path, std::shared_ptr<const Toc> toc)
{
    m_path = path;
    m_toc.reset();
    m_tocHash = 0;
    if (m_file.is_open()) m_file.close();
    if (!toc) return false;

    m_file.open(path, std::ios::binary);
    if (!m_file)
    {
        HE_LOG_ERROR(Pak, "Cannot open package '%s'", path.c_str());
        return false;
    }
    // The header carries the hash of the table it was written with: the same
    // hash means the same entries at the same offsets. A package replaced since
    // it was mounted (a patch over the old file) is refused, not misread.
    Hpak::FileHeader hdr{};
    m_file.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!m_file || std::memcmp(hdr.magic, Hpak::k_magic, 4) != 0 ||
        hdr.version != toc->version || hdr.tocHash != toc->hash ||
        hdr.entryCount != toc->entries.size())
    {
        HE_LOG_WARN(Pak, "Package '%s' changed since it was mounted (header differs)",
                     path.c_str());
        m_file.close();
        return false;
    }
    m_tocHash = hdr.tocHash;
    m_toc     = std::move(toc);
    return true;
}

bool HpakReader::open(const std::string& path)
{
    m_path = path;
    m_toc.reset();
    if (m_file.is_open()) m_file.close();

    // A packaged build that cannot mount its .hpak has no assets at all, so each
    // rejection reason is spelled out — "the game starts up empty" is otherwise
    // indistinguishable between a missing file, a foreign file and a bad version.
    m_file.open(path, std::ios::binary);
    if (!m_file)
    {
        HE_LOG_ERROR(Pak, "Cannot open package '%s'", path.c_str());
        return false;
    }

    Hpak::FileHeader hdr{};
    m_file.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!m_file)
    {
        HE_LOG_ERROR(Pak, "Package '%s' is truncated: header could not be read", path.c_str());
        return false;
    }
    if (std::memcmp(hdr.magic, Hpak::k_magic, 4) != 0)
    {
        HE_LOG_ERROR(Pak, "'%s' is not a HorizonEngine package (bad magic)", path.c_str());
        return false;
    }
    if (hdr.version < Hpak::k_oldestVersion || hdr.version > Hpak::k_version)
    {
        HE_LOG_ERROR(Pak, "Package '%s' has version %u, this build reads versions %u to %u — "
                          "re-export the project", path.c_str(),
                     static_cast<unsigned>(hdr.version),
                     static_cast<unsigned>(Hpak::k_oldestVersion),
                     static_cast<unsigned>(Hpak::k_version));
        return false;
    }

    // Read the whole TOC region so we can validate its hash before trusting it.
    const size_t tocBytes = static_cast<size_t>(hdr.entryCount) * sizeof(Hpak::EntryDesc);
    std::vector<uint8_t> toc(tocBytes);
    if (tocBytes > 0)
    {
        m_file.read(reinterpret_cast<char*>(toc.data()),
                    static_cast<std::streamsize>(tocBytes));
        if (!m_file)
        {
            HE_LOG_ERROR(Pak, "Package '%s' is truncated: only part of the %u-entry "
                              "table of contents is present", path.c_str(), hdr.entryCount);
            return false;
        }
    }
    if (Hpak::hash64ForVersion(hdr.version, toc.data(), toc.size()) != hdr.tocHash)
    {
        HE_LOG_ERROR(Pak, "Package '%s' has a corrupt table of contents (hash mismatch) — "
                          "the file is damaged or was modified", path.c_str());
        return false; // corrupt / truncated TOC
    }
    m_tocHash = hdr.tocHash;

    auto table = std::make_shared<Toc>();
    table->hash = hdr.tocHash;
    table->version = hdr.version;
    table->entries.resize(hdr.entryCount);
    for (uint32_t i = 0; i < hdr.entryCount; ++i)
    {
        Hpak::EntryDesc desc{};
        std::memcpy(&desc, toc.data() + static_cast<size_t>(i) * sizeof(desc), sizeof(desc));
        EntryMeta& e = table->entries[i];
        e.uuid        = { desc.uuidHi, desc.uuidLo };
        e.origSize    = desc.origSize;
        e.dataSize    = desc.dataSize;
        e.dataOffset  = desc.dataOffset;
        e.contentHash = desc.contentHash;
        std::memcpy(e.nonce, desc.nonce, sizeof(e.nonce));
        e.codec       = desc.codec;
        e.flags       = desc.entryFlags;
    }
    m_toc = std::move(table);
    HE_LOG_INFO(Pak, "Mounted package '%s': %u entry/-ies", path.c_str(), hdr.entryCount);
    return true;
}

const HpakReader::EntryMeta* HpakReader::find(const HE::UUID& id) const
{
    if (!m_toc) return nullptr;
    const std::vector<EntryMeta>& entries = m_toc->entries;
    // TOC is ascending by (hi,lo) → binary search.
    auto it = std::lower_bound(entries.begin(), entries.end(), id,
        [](const EntryMeta& e, const HE::UUID& key) {
            return e.uuid.hi != key.hi ? e.uuid.hi < key.hi : e.uuid.lo < key.lo;
        });
    if (it != entries.end() && it->uuid == id) return &*it;
    return nullptr;
}

uint64_t HpakReader::entrySize(const HE::UUID& id) const
{
    const EntryMeta* e = find(id);
    return e ? e->origSize : 0;
}

bool HpakReader::hasEntry(const HE::UUID& id) const
{
    return find(id) != nullptr;
}

std::vector<HE::UUID> HpakReader::enumerate() const
{
    std::vector<HE::UUID> ids;
    if (!m_toc) return ids;
    ids.reserve(m_toc->entries.size());
    for (const auto& e : m_toc->entries)
        ids.push_back(e.uuid);
    return ids;
}

const HpakReader::EntryMeta* HpakReader::readStoredBytes(const HE::UUID& id,
                                                         std::vector<uint8_t>& out,
                                                         const std::function<bool()>& stop,
                                                         bool* stopped) const
{
    const EntryMeta* e = find(id);
    // Use is_open() (independent of stream state), NOT operator bool(): a prior
    // failed read leaves a sticky failbit on this persistent handle, and testing
    // it here — before clear() — would make one bad entry poison every later read.
    if (!e || !m_file.is_open())
    {
        HE_LOG_ERROR(Pak, "Package read failed for %016llx%016llx: %s",
                     static_cast<unsigned long long>(id.hi),
                     static_cast<unsigned long long>(id.lo),
                     e ? "the package file is not open" : "no such entry in this package");
        return nullptr;
    }

    // Reject implausibly large sizes up front: origSize/dataSize are uint32 (up to
    // ~4 GB) but the LZ4 and OpenSSL update APIs take int, so a crafted entry with
    // size > INT_MAX would overflow the cast. Also avoids a huge speculative alloc.
    if (e->dataSize > 0x7FFFFFFFu || e->origSize > 0x7FFFFFFFu)
    {
        HE_LOG_ERROR(Pak, "Package entry %016llx%016llx declares an implausible size "
                          "(stored %u, original %u) and was rejected",
                     static_cast<unsigned long long>(id.hi),
                     static_cast<unsigned long long>(id.lo), e->dataSize, e->origSize);
        return nullptr;
    }

    m_file.clear(); // drop any sticky fail/eof bits from a previous read
    m_file.seekg(static_cast<std::streamoff>(e->dataOffset));
    if (!m_file)
    {
        HE_LOG_ERROR(Pak, "Package seek to offset %llu failed for entry %016llx%016llx",
                     static_cast<unsigned long long>(e->dataOffset),
                     static_cast<unsigned long long>(id.hi),
                     static_cast<unsigned long long>(id.lo));
        return nullptr;
    }

    out.resize(e->dataSize);
    // In blocks, so a caller with a stop condition can leave a large entry half-read.
    constexpr uint64_t kBlock = 4ull << 20; // 4 MiB
    for (uint64_t done = 0; done < e->dataSize;)
    {
        if (done > 0 && stop && stop())
        {
            if (stopped) *stopped = true;
            std::vector<uint8_t>().swap(out);
            return nullptr;
        }
        const uint64_t n = std::min<uint64_t>(kBlock, e->dataSize - done);
        m_file.read(reinterpret_cast<char*>(out.data() + done), static_cast<std::streamsize>(n));
        if (!m_file)
        {
            HE_LOG_ERROR(Pak, "Package read of %u byte(s) failed for entry %016llx%016llx "
                              "— the file is truncated", e->dataSize,
                         static_cast<unsigned long long>(id.hi),
                         static_cast<unsigned long long>(id.lo));
            return nullptr;
        }
        done += n;
    }
    if (stop && stop())
    {
        if (stopped) *stopped = true;
        std::vector<uint8_t>().swap(out);
        return nullptr;
    }

    // Content-hash check on the stored bytes (corruption detection). Verified here,
    // before either caller uses them — a corrupt entry must be repacked from source,
    // never carried verbatim into the next archive nor decoded into an asset.
    if (Hpak::hash64ForVersion(m_toc->version, out.data(), out.size()) != e->contentHash)
    {
        HE_LOG_ERROR(Pak, "Package entry %016llx%016llx failed its content hash check — "
                          "the data is corrupt",
                     static_cast<unsigned long long>(id.hi),
                     static_cast<unsigned long long>(id.lo));
        return nullptr;
    }
    return e;
}

bool HpakReader::readStoredEntry(const HE::UUID& id, StoredEntry& out) const
{
    const EntryMeta* e = readStoredBytes(id, out.data);
    if (!e) return false;

    // No flag filtering here (unlike readEntry): this is the verbatim re-pack path,
    // and HpakWriter is the one that decides which flags it can carry over.
    out.origSize    = e->origSize;
    // In the CURRENT version's hash, because the writer copies it into a current
    // package as is. The bytes were just verified, so rehashing them is safe.
    out.contentHash = m_toc->version == Hpak::k_version
                    ? e->contentHash : Hpak::hash64(out.data.data(), out.data.size());
    out.codec       = e->codec;
    out.flags       = e->flags;
    std::memcpy(out.nonce, e->nonce, sizeof(out.nonce));
    return true;
}

std::vector<uint8_t> HpakReader::readEntry(const HE::UUID& id, const uint8_t key[32]) const
{
    return readEntry(id, key, {}, nullptr);
}

std::vector<uint8_t> HpakReader::decodeStored(const HE::UUID& id, StoredEntry&& s, const uint8_t key[32],
                                              const std::function<bool()>& stop, bool* stopped)
{
    if (stopped) *stopped = false;
    const auto stopNow = [&]
    {
        if (!stop || !stop()) return false;
        if (stopped) *stopped = true;
        return true;
    };

    // Reserved entry flags this build cannot honour. kFlagUsesDict says the payload
    // was compressed against a shared zstd dictionary; this reader decodes without
    // one, so the result would be a decode error at best and plausible-looking
    // GARBAGE at worst. kFlagBlockFramed likewise announces a framing this decode
    // path does not implement. Both are refused explicitly — silently ignoring a
    // flag that changes how the bytes must be read is how corrupt assets reach the
    // engine. (Supporting them means a real dictionary/framing section in the
    // format, not clearing this check.)
    if (s.flags & (Hpak::kFlagUsesDict | Hpak::kFlagBlockFramed))
    {
        HE_LOG_ERROR(Pak, "Package entry %016llx%016llx uses features this build cannot "
                          "decode (flags 0x%x: %s%s)",
                     static_cast<unsigned long long>(id.hi),
                     static_cast<unsigned long long>(id.lo), s.flags,
                     (s.flags & Hpak::kFlagUsesDict)     ? "shared dictionary " : "",
                     (s.flags & Hpak::kFlagBlockFramed)  ? "block framing"      : "");
        return {};
    }

    // Step 1: decrypt (AES-256-GCM; order matches write: compress → encrypt).
    // The auth tag makes a wrong key / tampered pak fail here rather than
    // silently yielding garbage.
    if (s.flags & Hpak::kFlagEncrypted)
    {
        if (!key)
        {
            HE_LOG_ERROR(Pak, "Package entry %016llx%016llx is encrypted but no key was "
                              "supplied", static_cast<unsigned long long>(id.hi),
                         static_cast<unsigned long long>(id.lo));
            return {};                       // encrypted entry needs a key
        }
        std::vector<uint8_t> pt;
        if (!Hpak::aesGcmDecrypt(key, s.nonce, s.data.data(), s.data.size(), pt))
        {
            HE_LOG_ERROR(Pak, "Package entry %016llx%016llx failed to decrypt — wrong key, "
                              "tampered data, or no crypto backend in this build",
                         static_cast<unsigned long long>(id.hi),
                         static_cast<unsigned long long>(id.lo));
            return {};                        // wrong key / tampered / no backend
        }
        s.data = std::move(pt);
        if (stopNow()) return {};
    }

    // Step 2: decompress by codec
    switch (static_cast<Hpak::Codec>(s.codec))
    {
    case Hpak::Codec::Store:
        return std::move(s.data);

    case Hpak::Codec::LZ4:
    {
#ifdef HE_HAVE_LZ4
        if (s.origSize == 0) return {};
        std::vector<uint8_t> out(s.origSize);
        const int result = LZ4_decompress_safe(
            reinterpret_cast<const char*>(s.data.data()),
            reinterpret_cast<char*>(out.data()),
            static_cast<int>(s.data.size()),
            static_cast<int>(s.origSize));
        if (result != static_cast<int>(s.origSize))
        {
            HE_LOG_ERROR(Pak, "LZ4 decode of entry %016llx%016llx produced %d byte(s), "
                              "expected %u", static_cast<unsigned long long>(id.hi),
                         static_cast<unsigned long long>(id.lo), result, s.origSize);
            return {};
        }
        return out;
#else
        HE_LOG_ERROR(Pak, "%s", "Package entry is LZ4-compressed but this build has no LZ4");
        return {};
#endif
    }

    case Hpak::Codec::Zstd:
    {
#ifdef HE_HAVE_ZSTD
        if (s.origSize == 0) return {};
        std::vector<uint8_t> out(s.origSize);
        size_t result = 0;
        if (!stop)
            result = ZSTD_decompress(out.data(), out.size(), s.data.data(), s.data.size());
        else
        {
            // Stoppable: the same decode in 4 MiB output windows. Ends like
            // ZSTD_decompress does, every frame complete and nothing left over.
            std::unique_ptr<ZSTD_DCtx, size_t (*)(ZSTD_DCtx*)> dctx(ZSTD_createDCtx(), ZSTD_freeDCtx);
            if (!dctx) return {};
            ZSTD_inBuffer in{ s.data.data(), s.data.size(), 0 };
            size_t pending = 1;   // last return of decompressStream: 0 = frame complete
            constexpr size_t kWindow = size_t(4) << 20;
            while (result < out.size() || in.pos < in.size)
            {
                if (stopNow()) return {};
                ZSTD_outBuffer o{ out.data(), std::min(out.size(), result + kWindow), result };
                const size_t before = o.pos, consumed = in.pos;
                pending = ZSTD_decompressStream(dctx.get(), &o, &in);
                if (ZSTD_isError(pending)) { result = pending; break; }
                result = o.pos;
                if (o.pos == before && in.pos == consumed) break;   // no progress: truncated or too long
            }
            // A frame cut short, or input left over that did not fit.
            if (!ZSTD_isError(result) && (pending != 0 || in.pos != in.size)) result = 0;
        }
        if (ZSTD_isError(result) || result != s.origSize)
        {
            HE_LOG_ERROR(Pak, "zstd decode of entry %016llx%016llx failed: %s",
                         static_cast<unsigned long long>(id.hi),
                         static_cast<unsigned long long>(id.lo),
                         ZSTD_isError(result) ? ZSTD_getErrorName(result)
                                              : "size mismatch");
            return {};
        }
        return out;
#else
        HE_LOG_ERROR(Pak, "%s", "Package entry is zstd-compressed but this build has no zstd");
        return {};
#endif
    }
    }
    HE_LOG_ERROR(Pak, "Package entry %016llx%016llx uses unknown codec %u",
                 static_cast<unsigned long long>(id.hi),
                 static_cast<unsigned long long>(id.lo), static_cast<unsigned>(s.codec));
    return {};
}

bool HpakReader::readStoredStoppable(const HE::UUID& id, StoredEntry& out,
                                     const std::function<bool()>& stop, bool* stopped) const
{
    if (stopped) *stopped = false;
    const EntryMeta* e = readStoredBytes(id, out.data, stop, stopped);
    if (!e) return false;
    out.origSize    = e->origSize;
    out.contentHash = 0;   // decode path: the bytes were verified above, nobody re-packs them
    out.codec       = e->codec;
    out.flags       = e->flags;
    std::memcpy(out.nonce, e->nonce, sizeof(out.nonce));
    return true;
}

std::vector<uint8_t> HpakReader::readEntry(const HE::UUID& id, const uint8_t key[32],
                                           const std::function<bool()>& stop, bool* stopped) const
{
    StoredEntry stored;
    if (!readStoredStoppable(id, stored, stop, stopped)) return {};
    return decodeStored(id, std::move(stored), key, stop, stopped);
}
