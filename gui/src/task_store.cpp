#include "task_store.h"

#include <cstring>
#include <type_traits>

namespace {

struct Header
{
    char magic[8];
    quint32 format, byteOrder;
    quint32 recordSize[TaskStore::Parts + 1];      // one more: keeps the size of the header a multiple of eight
    qint64 sourceSize, sourceTime;
    qint64 offset[TaskStore::Parts], count[TaskStore::Parts];
    qint64 metaOffset, metaSize;
    quint32 metaCheck, unused;
};

constexpr char kMagic[8] = {'E', 'v', 'a', 'H', 'P', 'X', 'T', 'C'};
constexpr quint32 kFormat = 1;                     // one more whenever the records, the meta data or the way they are computed change
constexpr quint32 kByteOrder = 0x01020304;
constexpr quint32 kRecordSize[TaskStore::Parts + 1] = {sizeof(TaskSlice), sizeof(TaskRecord), sizeof(TaskDep), sizeof(TaskWake),
                                                       sizeof(TaskParcel), sizeof(qint64), 0};
static_assert(sizeof(Header) % 8 == 0 && sizeof(TaskSlice) == 40 && sizeof(TaskRecord) == 64 && sizeof(TaskDep) == 24
              && sizeof(TaskWake) == 32 && sizeof(TaskParcel) == 32, "the records of the cache have no holes");
static_assert(std::is_trivially_copyable_v<TaskSlice> && std::is_trivially_copyable_v<TaskRecord>, "the records are copied as bytes");

quint32 checkOf(const QByteArray &b)               // FNV-1a
{
    quint32 h = 2166136261u;
    for (char c : b)
        h = (h ^ quint8(c)) * 16777619u;
    return h;
}

} // namespace

void TaskStore::clear()
{
    slices = {};
    tasks = {};
    deps = {};
    wakes = {};
    parcels = {};
    rowStart = {};
    meta.clear();
    if (m_map && m_file)
        m_file->unmap(m_map);
    else if (m_map && m_temp)
        m_temp->unmap(m_map);
    m_map = nullptr;
    m_file.reset();
    m_temp.reset();
    m_memory.reset();
    m_size = 0;
}

quint32 TaskStore::indexOf(quint64 task) const
{
    const TaskRecord *it = std::lower_bound(tasks.begin(), tasks.end(), task, [](const TaskRecord &t, quint64 id) { return t.id < id; });
    return it != tasks.end() && it->id == task ? quint32(it - tasks.begin()) : kNone;
}

void TaskStore::setSpans(char *base, const qint64 (&offset)[Parts], const qint64 (&count)[Parts])
{
    auto set = [&](auto &span, int part) {
        using T = std::remove_reference_t<decltype(*span.b)>;
        span.b = reinterpret_cast<T *>(base + offset[part]);
        span.e = span.b + count[part];
    };
    set(slices, Slices);
    set(tasks, Tasks);
    set(deps, Deps);
    set(wakes, Wakes);
    set(parcels, Parcels);
    set(rowStart, RowStart);
}

bool TaskStore::open(const QString &cacheFile, qint64 sourceSize, qint64 sourceTime)
{
    clear();
    auto file = std::make_unique<QFile>(cacheFile);
    if (!file->open(QIODevice::ReadOnly))
        return false;
    Header h;
    const qint64 size = file->size();
    if (file->read(reinterpret_cast<char *>(&h), sizeof h) != qint64(sizeof h) || std::memcmp(h.magic, kMagic, sizeof kMagic) != 0
        || h.format != kFormat || h.byteOrder != kByteOrder || std::memcmp(h.recordSize, kRecordSize, sizeof kRecordSize) != 0
        || h.sourceSize != sourceSize || h.sourceTime != sourceTime)
        return false;
    // a file that was cut off or damaged is not used
    for (int p = 0; p < Parts; ++p)
        if (h.offset[p] < qint64(sizeof h) || h.offset[p] % 8 || h.count[p] < 0 || h.offset[p] > size || h.count[p] > (size - h.offset[p]) / qint64(kRecordSize[p]))
            return false;
    if (h.metaOffset < qint64(sizeof h) || h.metaSize < 0 || h.metaOffset > size || h.metaSize != size - h.metaOffset || h.count[RowStart] < 2)
        return false;
    if (!file->seek(h.metaOffset))
        return false;
    meta = file->read(h.metaSize);
    if (meta.size() != h.metaSize || checkOf(meta) != h.metaCheck)
        return false;
    m_map = file->map(0, size);
    if (!m_map)
        return false;
    m_file = std::move(file);
    m_size = size;
    setSpans(reinterpret_cast<char *>(m_map), h.offset, h.count);
    qint64 last = 0;
    for (qint64 at : rowStart) {
        if (at < last) {
            clear();
            return false;
        }
        last = at;
    }
    if (rowStart[0] != 0 || last != slices.size()) {
        clear();
        return false;
    }
    return true;
}

bool TaskStore::allocate(const qint64 (&count)[Parts], const QString &dir)
{
    clear();
    qint64 at = sizeof(Header);
    for (int p = 0; p < Parts; ++p) {
        m_offset[p] = at;
        m_count[p] = count[p];
        at += count[p] * qint64(kRecordSize[p]);
    }
    m_size = at;
    if (dir.isEmpty()) {
        m_memory.reset(new quint64[size_t(m_size / 8)]);
        setSpans(reinterpret_cast<char *>(m_memory.get()), m_offset, m_count);
        return true;
    }
    m_temp = std::make_unique<QTemporaryFile>(QDir(dir).filePath(QStringLiteral(".evahpx-XXXXXX.tmp")));
    if (!m_temp->open()) {
        clear();
        return false;
    }
    // written once in full: a disk or a quota that is too small shows here and not later as a crash in the mapped memory
    const QByteArray zeros(1 << 20, '\0');
    for (qint64 left = m_size; left > 0;) {
        const qint64 n = m_temp->write(zeros.constData(), std::min<qint64>(left, zeros.size()));
        if (n <= 0) {
            clear();
            return false;
        }
        left -= n;
    }
    if (!m_temp->flush() || !(m_map = m_temp->map(0, m_size))) {
        clear();
        return false;
    }
    setSpans(reinterpret_cast<char *>(m_map), m_offset, m_count);
    return true;
}

void TaskStore::shrink(int part, qint64 count)
{
    m_count[part] = count;
    setSpans(m_map ? reinterpret_cast<char *>(m_map) : reinterpret_cast<char *>(m_memory.get()), m_offset, m_count);
}

bool TaskStore::finish(const QString &cacheFile, qint64 sourceSize, qint64 sourceTime)
{
    if (!m_temp)
        return true;
    Header h = {};
    std::memcpy(h.magic, kMagic, sizeof kMagic);
    h.format = kFormat;
    h.byteOrder = kByteOrder;
    std::memcpy(h.recordSize, kRecordSize, sizeof kRecordSize);
    h.sourceSize = sourceSize;
    h.sourceTime = sourceTime;
    std::copy(m_offset, m_offset + Parts, h.offset);
    std::copy(m_count, m_count + Parts, h.count);
    h.metaOffset = m_size;
    h.metaSize = meta.size();
    h.metaCheck = checkOf(meta);
    m_temp->unmap(m_map);
    m_map = nullptr;
    bool ok = m_temp->seek(m_size) && m_temp->write(meta) == meta.size() && m_temp->seek(0)
        && m_temp->write(reinterpret_cast<const char *>(&h), sizeof h) == qint64(sizeof h) && m_temp->flush();
    if (ok) {
        m_temp->setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
        QFile::remove(cacheFile);                  // an old one
        ok = m_temp->rename(cacheFile);
        if (ok)
            m_temp->setAutoRemove(false);
    }
    m_temp.reset();
    return ok && open(cacheFile, sourceSize, sourceTime);
}
