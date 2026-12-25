#ifndef EVAHPX_TASK_STORE_H
#define EVAHPX_TASK_STORE_H

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryFile>

#include <algorithm>
#include <memory>
#include <vector>

// The data of a task file in the form in which the viewer works with them: a few arrays of records without pointers. They lie in the
// memory of the program or, for a big task file, in a cache file (<task file>.cache) that is mapped into memory: the system reads the
// parts that are looked at and gives the memory back when it is needed for something else, so a recording can be bigger than the memory.
// The cache is made when a big task file is opened for the first time and is used as long as the task file does not change.
// It can be deleted at any time.

// One time a task ran on a worker thread. The slices of a worker thread (a row) lie one after the other, sorted by start.
struct TaskSlice
{
    double t0, t1;
    quint32 task;             // index into the tasks
    quint32 next;             // the next slice of the same task (in the order of the rows, then by time), kNone: this is the last one
    qint32 name;
    float excl;               // microseconds in which this slice ran itself (not the tasks that ran inside it)
    float gap;                // a joined slice (see TaskFile::kJoinUs): the sum of the gaps between its pieces
    quint32 pieces : 30;      // ... and how many pieces it is made of
    quint32 end : 2;          // 0 finished, 1 yielded, 2 suspended
    double ran() const { return t1 - t0 - gap; }
    double share() const { return pieces > 1 && t1 > t0 ? std::max(0.0, ran() / (t1 - t0)) : 1.0; }   // of the time from t0 to t1
};

// A task, sorted by id
struct TaskRecord
{
    quint64 id, parent;       // parent: 0 if it is not known
    double created;           // -1: unknown
    double t0, t1;            // start of its first and end of its last slice
    quint32 first;            // its first slice in the order of the rows, the others follow with TaskSlice::next
    quint32 parentIndex;      // the parent as an index into the tasks, kNone if it is not in the file
    qint32 name;              // of the slice that starts first
    float run;                // the sum of excl
    qint32 firstRow, lastRow; // the rows in which it starts and ends
};

struct TaskDep                // sorted by tFrom
{
    double tFrom, tTo;
    qint32 fromRow, toRow;
};

struct TaskWake
{
    double t0, t1;
    qint32 loc, from, to, unused;
};

struct TaskParcel             // sorted by the id (hi, lo)
{
    quint64 hi, lo;
    qint32 sendLoc, sendWorker, recvLoc, recvWorker;      // -1: not known
    bool operator<(const TaskParcel &o) const { return hi != o.hi ? hi < o.hi : lo < o.lo; }
};

template <typename T>
struct Span
{
    T *b = nullptr;
    T *e = nullptr;
    T *begin() const { return b; }
    T *end() const { return e; }
    qsizetype size() const { return e - b; }
    bool isEmpty() const { return b == e; }
    T &operator[](qsizetype i) const { return b[i]; }
};

class TaskStore
{
public:
    static constexpr quint32 kNone = 0xFFFFFFFFu;
    enum { Slices, Tasks, Deps, Wakes, Parcels, RowStart, Parts };

    // while the store is built the arrays are written, afterwards they are only read (a mapped cache is mapped read only)
    Span<TaskSlice> slices;
    Span<TaskRecord> tasks;
    Span<TaskDep> deps;
    Span<TaskWake> wakes;
    Span<TaskParcel> parcels;
    Span<qint64> rowStart;    // row r: the slices from rowStart[r] to rowStart[r + 1]
    QByteArray meta;          // names, rows and so on (TaskFile::readMeta)

    void clear();
    bool inFile() const { return m_map != nullptr; }
    int rowOf(quint32 slice) const
    {
        return int(std::upper_bound(rowStart.begin(), rowStart.end(), qint64(slice)) - rowStart.begin()) - 1;
    }
    quint32 indexOf(quint64 task) const;      // kNone if there is no such task

    // Reads a cache file. False if it does not belong to this version of the task file (its size and time) or of the viewer.
    bool open(const QString &cacheFile, qint64 sourceSize, qint64 sourceTime);
    // Room for the arrays: in memory (dir is empty) or in a new file in dir. False if there is no room.
    bool allocate(const qint64 (&count)[Parts], const QString &dir);
    void shrink(int part, qint64 count);      // fewer deps or parcels than there was room for
    // The arrays and meta are complete: a store in a file becomes cacheFile and is mapped again, read only.
    bool finish(const QString &cacheFile, qint64 sourceSize, qint64 sourceTime);

private:
    void setSpans(char *base, const qint64 (&offset)[Parts], const qint64 (&count)[Parts]);
    std::unique_ptr<quint64[]> m_memory;
    std::unique_ptr<QTemporaryFile> m_temp;
    std::unique_ptr<QFile> m_file;
    uchar *m_map = nullptr;
    qint64 m_offset[Parts] = {}, m_count[Parts] = {};
    qint64 m_size = 0;
};

// Records that are collected before it is known how many there are: in memory, or in a temporary file in dir
template <typename T>
class Spool
{
public:
    explicit Spool(const QString &dir)
    {
        if (!dir.isEmpty()) {
            m_file = std::make_unique<QTemporaryFile>(QDir(dir).filePath(QStringLiteral(".evahpx-XXXXXX.tmp")));
            m_ok = m_file->open();
        }
    }
    void add(const T &x)
    {
        m_buffer.push_back(x);
        ++m_count;
        if (m_file && m_buffer.size() >= kChunk)
            flush();
    }
    qint64 size() const { return m_count; }
    bool ok() const { return m_ok; }
    // all records, nullptr if there are none or if they could not be written (ok() is false then)
    const T *data()
    {
        if (!m_file)
            return m_buffer.data();
        flush();
        if (!m_ok || m_count == 0)
            return nullptr;
        if (!m_map) {
            m_ok = m_file->flush();
            m_map = m_ok ? m_file->map(0, m_count * qint64(sizeof(T))) : nullptr;
            m_ok = m_map != nullptr;
        }
        return reinterpret_cast<const T *>(m_map);
    }

private:
    static constexpr size_t kChunk = 32768;
    void flush()
    {
        const qint64 bytes = qint64(m_buffer.size() * sizeof(T));
        if (m_ok && bytes)
            m_ok = m_file->write(reinterpret_cast<const char *>(m_buffer.data()), bytes) == bytes;
        m_buffer.clear();
    }
    std::vector<T> m_buffer;
    std::unique_ptr<QTemporaryFile> m_file;
    uchar *m_map = nullptr;
    qint64 m_count = 0;
    bool m_ok = true;
};

#endif // EVAHPX_TASK_STORE_H
