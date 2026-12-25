#include "task_file.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QList>
#include <QPair>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStorageInfo>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <vector>

namespace {

// Splits a CSV line in place: the fields end with NUL, a field in quotes is unquoted ("" is a quote).
// Returns the number of fields, -1 if a quote is not closed.
int splitInPlace(char *s, char **fields, int maxFields)
{
    int n = 0;
    while (n < maxFields) {
        if (*s == '"') {
            char *out = ++s;
            fields[n++] = out;
            for (;;) {
                if (*s == '"') {
                    if (s[1] == '"') {
                        *out++ = '"';
                        s += 2;
                        continue;
                    }
                    ++s;
                    break;
                }
                if (*s == 0)
                    return -1;
                *out++ = *s++;
            }
            *out = 0;
            if (*s == ',') {
                ++s;
                continue;
            }
            return n;
        }
        fields[n++] = s;
        while (*s && *s != ',')
            ++s;
        if (*s == ',') {
            *s++ = 0;
            continue;
        }
        return n;
    }
    return n;
}

constexpr int kMaxFields = 16;

// The id of a parcel ("%016x:%016x") as two numbers; an id that looks different gives a hash
void parcelKey(const char *id, quint64 &hi, quint64 &lo)
{
    char *end = nullptr;
    if (std::strlen(id) == 33 && id[16] == ':') {
        hi = std::strtoull(id, &end, 16);
        if (end == id + 16) {
            lo = std::strtoull(id + 17, &end, 16);
            if (end == id + 33)
                return;
        }
    }
    const QByteArray h = QCryptographicHash::hash(QByteArray(id), QCryptographicHash::Md5);
    std::memcpy(&hi, h.constData(), 8);
    std::memcpy(&lo, h.constData() + 8, 8);
}

// The index of x in the sorted ids v, searched from the place where the last one was found: the ids of tasks that follow each other are close
quint32 findFrom(const std::vector<quint64> &v, quint64 x, size_t &hint)
{
    auto lo = v.begin(), hi = v.end();
    if (hint < v.size()) {
        if (v[hint] <= x) {
            size_t step = 1;
            while (hint + step < v.size() && v[hint + step] < x)
                step *= 2;
            lo = v.begin() + qint64(hint + step / 2);
            hi = v.begin() + qint64(std::min(v.size(), hint + step + 1));
        } else {
            size_t step = 1;
            while (step < hint && v[hint - step] > x)
                step *= 2;
            hi = v.begin() + qint64(hint - step / 2);
            lo = v.begin() + qint64(step < hint ? hint - step : 0);
        }
    }
    const auto it = std::lower_bound(lo, hi, x);
    if (it == v.end() || *it != x)
        return TaskStore::kNone;
    hint = size_t(it - v.begin());
    return quint32(hint);
}

// Where the cache of a task file can be: next to it, or in the cache folder of the user if that folder cannot be written
QStringList cachePlaces(const QFileInfo &file)
{
    const QString path = file.absoluteFilePath();
    const QByteArray hash = QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
    return {path + QStringLiteral(".cache"),
            QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation))
                .filePath(QStringLiteral("tasks/%1-%2.cache").arg(file.fileName(), QString::fromLatin1(hash)))};
}

qint64 cacheLimit()
{
    const QByteArray v = qgetenv("EVAHPX_TASK_CACHE").trimmed().toLower();
    if (v == "off")
        return -1;
    if (v == "always")
        return 0;
    bool ok = false;
    const double mb = v.toDouble(&ok);
    return ok && mb >= 0 ? qint64(mb * 1e6) : TaskFile::kCacheBytes;
}

} // namespace

TaskFile::TaskFile(QObject *parent) : QObject(parent) {}

bool TaskFile::isTaskFile(const QUrl &url) const
{
    QString path = url.scheme() == QLatin1String("qrc") ? QLatin1Char(':') + url.path()
                                                          : (url.isLocalFile() ? url.toLocalFile() : url.toString());
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = f.readLine(64);
    return head.startsWith("# evahpx_tasks_csv") || head.startsWith("# eduhpx_tasks_csv");    // eduhpx: files written before the rename
}

QUrl TaskFile::companion(const QUrl &url) const
{
    if (!url.isLocalFile())
        return QUrl();
    const QFileInfo info(url.toLocalFile());
    const QDir dir = info.dir();
    const QString base = info.completeBaseName();      // "run", "foo", "foo.tasks"
    const bool isTasks = isTaskFile(url);
    QStringList candidates;
    if (isTasks) {
        if (base.endsWith(QLatin1String(".tasks")))
            candidates << base.left(base.size() - 6) + QLatin1String(".csv");
        candidates << QStringLiteral("run.csv");
    } else {
        candidates << base + QLatin1String(".tasks.csv") << QStringLiteral("tasks.csv");
    }
    for (const QString &name : std::as_const(candidates)) {
        const QString path = dir.filePath(name);
        if (path == info.absoluteFilePath() || !QFile::exists(path))
            continue;
        if (isTaskFile(QUrl::fromLocalFile(path)) != isTasks)
            return QUrl::fromLocalFile(path);
    }
    return QUrl();
}

void TaskFile::fail(const QString &message)
{
    m_loaded = false;
    m_error = message;
    m_rows.clear();
    m_store.clear();
    emit changed();
}

void TaskFile::unload()
{
    m_loaded = false;
    m_error.clear();
    m_name.clear();
    m_rows.clear();
    m_store.clear();
    m_rowLabels.clear();
    m_rowLoc.clear();
    m_rowIndex.clear();
    m_rowWorker.clear();
    m_rowKeys.clear();
    m_tmin = m_tmax = 0;
    m_tileHome.clear();
    m_nameFamily.clear();
    m_internalSlices = 0;
    m_nameInternal.clear();
    m_names.clear();
    m_nameCount.clear();
    m_nameTotal.clear();
    m_taskCount = m_sliceCount = m_localities = 0;
    m_pieceCount = 0;
    emit changed();
}

bool TaskFile::load(const QUrl &url)
{
    const QString path = url.scheme() == QLatin1String("qrc") ? QLatin1Char(':') + url.path()
                                                                : (url.isLocalFile() ? url.toLocalFile() : url.toString());
    const QFileInfo info(path);
    const QString shown = info.fileName();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return fail(tr("Cannot open %1").arg(shown)), false;

    unload();
    const qint64 limit = cacheLimit(), size = info.size(), time = info.lastModified().toMSecsSinceEpoch();
    const bool big = limit >= 0 && size >= limit && !path.startsWith(QLatin1Char(':'));
    const QStringList places = big ? cachePlaces(info) : QStringList();
    bool ready = false;
    for (const QString &place : places) {
        ready = m_store.open(place, size, time) && readMeta();
        if (ready)
            break;
    }
    for (const QString &place : places) {
        if (ready)
            break;
        // the temporary files and the cache are together not bigger than two and a half times the task file
        const QString dir = QFileInfo(place).path();
        if (place != places.first())
            QDir().mkpath(dir);
        const QStorageInfo disk(dir);
        if (!QFileInfo(dir).isWritable() || (disk.isValid() && disk.bytesAvailable() < size * 5 / 2 + 100'000'000))
            continue;
        const Built built = build(f, shown, dir);
        if (built == Built::Failed)
            return false;
        ready = built == Built::Ok && m_store.finish(place, size, time) && readMeta();
    }
    if (!ready && (build(f, shown, QString()) != Built::Ok || !readMeta())) {
        if (m_error.isEmpty())
            fail(tr("%1 cannot be read").arg(shown));
        return false;
    }
    if (m_name.isEmpty())
        m_name = shown;
    // tilemap.txt next to the task file (written by a Cholesky run): "generation placed row col worker" per tile, the last generation counts
    {
        QFile tm(QFileInfo(path).dir().filePath(QStringLiteral("tilemap.txt")));
        if (tm.open(QIODevice::ReadOnly | QIODevice::Text)) {
            int last = -1;
            QHash<quint32, int> home;
            while (!tm.atEnd()) {
                const QList<QByteArray> f = tm.readLine().simplified().split(' ');
                if (f.size() != 5)
                    continue;
                const int gen = f[0].toInt(), i = f[2].toInt(), j = f[3].toInt(), w = f[4].toInt();
                if (gen > last) {
                    last = gen;
                    home.clear();
                }
                if (gen == last && w >= 0)
                    home.insert(quint32(i) << 16 | quint32(j), w);
            }
            m_tileHome = home;
        }
    }
    m_loaded = true;
    m_error.clear();
    emit changed();
    return true;
}

TaskFile::Built TaskFile::build(QFile &f, const QString &shown, const QString &dir)
{
    // what is known about the rows (threads) while the file is read: (locality << 16 | worker) -> the last slice and how many there were
    struct Raw
    {
        Slice s;
        quint64 task, parent;
        double created;
        quint32 row, unused;
    };
    struct RawRow
    {
        Raw last;
        bool any = false;
        quint32 number = 0;       // in the order in which the rows appear in the file
        qint64 count = 0;
    };
    struct RawDep { quint64 from, to; double t0, t1; };
    unload();
    f.seek(0);
    std::map<quint32, RawRow> rows;
    RawRow *row = nullptr;
    quint32 rowKey = 0;
    Spool<Raw> raws(dir);
    Spool<RawDep> rawDeps(dir);
    Spool<TaskWake> rawWakes(dir);
    Spool<TaskParcel> rawParcels(dir);
    std::vector<quint64> ids;                     // of the tasks
    QHash<QByteArray, int> nameIndex;
    constexpr int kCols = 13;                     // kind loc worker task name t0 t1 end parent created peer pieces gap
    int col[kCols];
    static const char *const colNames[kCols] = {"kind", "loc", "worker", "task", "name", "t0", "t1", "end", "parent", "created", "peer", "pieces", "gap"};
    std::fill(col, col + kCols, -1);
    bool versionSeen = false, headerSeen = false;
    int lineNo = 0;
    double tmin = 1e300, tmax = -1e300;
    auto put = [&](RawRow &r) {
        raws.add(r.last);
        ++r.count;
        r.any = false;
    };

    while (!f.atEnd()) {
        QByteArray line = f.readLine();
        ++lineNo;
        while (!line.isEmpty() && (line.back() == '\n' || line.back() == '\r'))
            line.chop(1);
        if (line.isEmpty())
            continue;
        if (line[0] == '#') {
            if (line.startsWith("# evahpx_tasks_csv") || line.startsWith("# eduhpx_tasks_csv")) {
                if (line.mid(18).trimmed().toInt() != 1)
                    return fail(tr("%1: format version %2 is not supported").arg(shown, QString::fromUtf8(line.mid(18).trimmed()))), Built::Failed;
                versionSeen = true;
            } else {
                for (const QByteArray &part : line.mid(1).trimmed().split(' ')) {
                    if (part.startsWith("run="))
                        m_name = QString::fromUtf8(part.mid(4));
                }
            }
            continue;
        }
        if (!versionSeen)
            return fail(tr("%1 is not an EvaHPX task file (it must start with \"# evahpx_tasks_csv 1\")").arg(shown)), Built::Failed;
        char *fields[kMaxFields];
        const int n = splitInPlace(line.data(), fields, kMaxFields);
        if (n < 0)
            return fail(tr("%1, line %2: a quote is not closed").arg(shown).arg(lineNo)), Built::Failed;
        if (!headerSeen) {
            for (int i = 0; i < n; ++i)
                for (int c = 0; c < kCols; ++c)
                    if (qstrcmp(fields[i], colNames[c]) == 0)
                        col[c] = i;
            for (int c : {0, 1, 2, 3, 4, 5, 6})
                if (col[c] < 0)
                    return fail(tr("%1: the column \"%2\" is missing").arg(shown, QString::fromLatin1(colNames[c]))), Built::Failed;
            headerSeen = true;
            continue;
        }
        auto field = [&](int c) -> const char * { return col[c] >= 0 && col[c] < n ? fields[col[c]] : ""; };
        const char *kind = field(0);
        if (qstrcmp(kind, "slice") == 0) {
            Raw x = {};
            Slice &s = x.s;
            const int loc = std::atoi(field(1)), worker = std::atoi(field(2));
            s.t0 = std::strtod(field(5), nullptr);
            s.t1 = std::strtod(field(6), nullptr);
            x.task = std::strtoull(field(3), nullptr, 10);
            x.parent = std::strtoull(field(8), nullptr, 10);
            x.created = *field(9) ? std::strtod(field(9), nullptr) : -1;
            const char *e = field(7);
            s.end = qstrcmp(e, "yielded") == 0 ? 1 : qstrcmp(e, "suspended") == 0 ? 2 : 0;
            s.pieces = 1;
            if (*field(11)) {
                s.pieces = quint32(std::max(1, std::atoi(field(11))));
                s.gap = float(std::strtod(field(12), nullptr));
            }
            m_pieceCount += s.pieces;
            tmin = std::min(tmin, s.t0);
            tmax = std::max(tmax, s.t1);
            const quint32 key = (quint32(loc) << 16) | quint32(worker & 0xFFFF);
            if (!row || key != rowKey) {
                const auto at = rows.try_emplace(key);
                row = &at.first->second;
                rowKey = key;
                if (at.second)
                    row->number = quint32(rows.size() - 1);
            }
            if (row->any) {
                Slice &prev = row->last.s;
                const double gap = s.t0 - prev.t1;
                if (row->last.task == x.task && prev.end == 1 && gap >= -0.5 && gap <= kJoinUs) {
                    prev.gap += float(std::max(0.0, gap)) + s.gap;
                    prev.pieces += s.pieces;
                    prev.t1 = s.t1;
                    prev.end = s.end;
                    continue;
                }
                put(*row);
            }
            const char *nm = field(4);
            if (std::strstr(nm, "\xEF\xBF\xBD"))         // the replacement character: HPX logged a name whose text was already gone
                nm = "<unnamed task>";
            const QByteArray nameKey = QByteArray::fromRawData(nm, int(strlen(nm)));
            auto it = nameIndex.find(nameKey);
            if (it == nameIndex.end()) {
                it = nameIndex.insert(QByteArray(nm), m_names.size());
                m_names.append(QString::fromUtf8(nm));
            }
            s.name = it.value();
            x.row = row->number;
            row->last = x;
            row->any = true;
            if (ids.empty() || ids.back() != x.task)
                ids.push_back(x.task);
        } else if (qstrcmp(kind, "send") == 0 || qstrcmp(kind, "recv") == 0) {      // which thread sent a parcel / ran its action
            TaskParcel e = {0, 0, -1, -1, -1, -1};
            parcelKey(field(10), e.hi, e.lo);
            (kind[0] == 's' ? e.sendLoc : e.recvLoc) = std::atoi(field(1));
            (kind[0] == 's' ? e.sendWorker : e.recvWorker) = std::atoi(field(2));
            rawParcels.add(e);
        } else if (qstrcmp(kind, "wake") == 0) {     // a value set on one worker thread woke a task that went on on another
            rawWakes.add({std::strtod(field(5), nullptr), std::strtod(field(6), nullptr), std::atoi(field(1)), std::atoi(field(2)), std::atoi(field(10)), 0});
        } else if (qstrcmp(kind, "dep") == 0) {
            rawDeps.add({std::strtoull(field(3), nullptr, 10), std::strtoull(field(10), nullptr, 10),
                         std::strtod(field(5), nullptr), std::strtod(field(6), nullptr)});
        }
    }
    if (!versionSeen)
        return fail(tr("%1 is not an EvaHPX task file (it must start with \"# evahpx_tasks_csv 1\")").arg(shown)), Built::Failed;
    if (rows.empty())
        return fail(tr("%1 holds no task").arg(shown)), Built::Failed;
    for (auto &kv : rows)
        if (kv.second.any)
            put(kv.second);
    if (raws.size() > std::numeric_limits<int>::max())
        return fail(tr("%1 holds too many tasks").arg(shown)), Built::Failed;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    m_nameInternal = QVector<char>(m_names.size(), 0);
    m_nameBg = QVector<char>(m_names.size(), 0);
    for (int i = 0; i < m_names.size(); ++i) {
        m_nameBg[i] = m_names[i] == QLatin1String("background_work");
        // tasks that HPX runs for itself: timers, AGAS (the namespaces), loading of components, start and stop, the stack switch
        static const char *const marks[] = {"timer", "namespace", "shutdown", "load_components", "pre_main", "run_helper",
                                            "trace_on_new_stack", "background", "agas"};
        const QString n = m_names[i].toLower();
        for (const char *m : marks)
            if (n.contains(QLatin1String(m)))
                m_nameInternal[i] = 1;
    }
    m_nameCount = QVector<int>(m_names.size(), 0);
    m_nameTotal = QVector<double>(m_names.size(), 0.0);

    // --- the arrays of the store
    const int rowCount = int(rows.size());
    const Raw *raw = raws.data();
    const RawDep *rawDep = rawDeps.data();
    const TaskWake *rawWake = rawWakes.data();
    const TaskParcel *rawParcel = rawParcels.data();
    if (!raws.ok() || !rawDeps.ok() || !rawWakes.ok() || !rawParcels.ok())
        return Built::NoRoom;
    const qint64 counts[TaskStore::Parts] = {raws.size(), qint64(ids.size()), rawDeps.size(), rawWakes.size(), rawParcels.size(), rowCount + 1};
    if (!m_store.allocate(counts, dir))
        return Built::NoRoom;
    const Span<TaskSlice> slices = m_store.slices;
    const Span<TaskRecord> tasks = m_store.tasks;
    std::copy(rawWake, rawWake + rawWakes.size(), m_store.wakes.begin());

    for (size_t t = 0; t < ids.size(); ++t)
        tasks[qsizetype(t)] = {ids[t], 0, -1, 1e300, -1e300, TaskStore::kNone, TaskStore::kNone, -1, 0, -1, -1};

    // every slice to its place in its row, and what follows from the slices for the tasks
    std::vector<qint64> place(static_cast<size_t>(rowCount));      // by the number of the row in the file
    std::vector<int> rowOfNumber(static_cast<size_t>(rowCount));
    {
        int r = 0;
        qint64 at = 0;
        for (const auto &kv : rows) {
            m_store.rowStart[r] = at;
            place[kv.second.number] = at;
            rowOfNumber[kv.second.number] = r++;
            at += kv.second.count;
            m_rowKeys.append(kv.first);
        }
        m_store.rowStart[r] = at;
    }
    size_t hint = 0;
    for (qint64 i = 0; i < raws.size(); ++i) {
        const Raw &x = raw[i];
        const int r = rowOfNumber[x.row];
        TaskSlice &s = slices[place[x.row]++];
        s = x.s;
        s.task = findFrom(ids, x.task, hint);
        s.next = TaskStore::kNone;
        TaskRecord &t = tasks[s.task];
        if (s.t0 < t.t0 || (s.t0 == t.t0 && r < t.firstRow)) {
            t.t0 = s.t0;
            t.firstRow = r;
            t.parent = x.parent;
            t.created = x.created;
            t.name = s.name;
        }
        if (s.t1 > t.t1 || (s.t1 == t.t1 && r < t.lastRow)) {
            t.t1 = s.t1;
            t.lastRow = r;
        }
    }
    hint = 0;
    for (TaskRecord &t : tasks)
        if (t.parent)
            t.parentIndex = findFrom(ids, t.parent, hint);

    std::vector<quint32> last(ids.size(), TaskStore::kNone);       // the last slice of every task so far
    QVector<qint64> open;
    for (int r = 0; r < rowCount; ++r) {
        TaskSlice *const v = slices.begin() + m_store.rowStart[r];
        const qint64 n = m_store.rowStart[r + 1] - m_store.rowStart[r];
        auto earlier = [](const Slice &a, const Slice &b) { return a.t0 < b.t0; };
        if (!std::is_sorted(v, v + n, earlier))
            std::stable_sort(v, v + n, earlier);
        // the time a slice ran itself: a task that runs another one inside (hpx_main waiting, for example) does not count that time
        open.clear();
        for (qint64 i = 0; i < n; ++i) {
            v[i].excl = float(v[i].ran());
            while (!open.isEmpty() && v[open.last()].t1 <= v[i].t0)
                open.removeLast();
            if (!open.isEmpty())
                v[open.last()].excl -= float(std::min(v[i].t1, v[open.last()].t1) - v[i].t0);
            open.append(i);
        }
        for (qint64 i = 0; i < n; ++i) {
            const Slice &s = v[i];
            const quint32 index = quint32(m_store.rowStart[r] + i);
            ++m_nameCount[s.name];
            if (m_nameInternal[s.name])
                ++m_internalSlices;
            m_nameTotal[s.name] += s.ran();
            tasks[s.task].run += std::max(0.0f, s.excl);
            quint32 &before = last[s.task];
            if (before == TaskStore::kNone)
                tasks[s.task].first = index;
            else
                slices[before].next = index;
            before = index;
        }
    }

    // the rows of the dependencies: the row of the first slice of a task
    qint64 deps = 0;
    size_t hintFrom = 0, hintTo = 0;
    for (qint64 i = 0; i < rawDeps.size(); ++i) {
        const quint32 from = findFrom(ids, rawDep[i].from, hintFrom), to = findFrom(ids, rawDep[i].to, hintTo);
        if (from != TaskStore::kNone && to != TaskStore::kNone)
            m_store.deps[deps++] = {rawDep[i].t0, rawDep[i].t1, m_store.rowOf(tasks[from].first), m_store.rowOf(tasks[to].first)};
    }
    m_store.shrink(TaskStore::Deps, deps);
    std::sort(m_store.deps.begin(), m_store.deps.end(), [](const TaskDep &a, const TaskDep &b) { return a.tFrom < b.tFrom; });

    // the parcels: what is known about the sender and about the receiver becomes one record
    const Span<TaskParcel> parcels = m_store.parcels;
    std::copy(rawParcel, rawParcel + rawParcels.size(), parcels.begin());
    std::stable_sort(parcels.begin(), parcels.end());
    qint64 known = 0;
    for (const TaskParcel &p : parcels) {
        if (known == 0 || parcels[known - 1] < p) {
            parcels[known++] = p;
            continue;
        }
        TaskParcel &q = parcels[known - 1];
        if (p.sendLoc >= 0) {
            q.sendLoc = p.sendLoc;
            q.sendWorker = p.sendWorker;
        }
        if (p.recvLoc >= 0) {
            q.recvLoc = p.recvLoc;
            q.recvWorker = p.recvWorker;
        }
    }
    m_store.shrink(TaskStore::Parcels, known);

    m_tmin = tmin;
    m_tmax = tmax;
    // name families: "av_gemm_12_5_3" and "av_gemm_3_1_0" share the colour of the first of them
    {
        static const QRegularExpression trailing(QStringLiteral("(_\\d+)+$"));
        QHash<QString, int> first;
        m_nameFamily.resize(m_names.size());
        for (int i = 0; i < m_names.size(); ++i) {
            QString key = m_names[i];
            key.remove(trailing);
            m_nameFamily[i] = key == m_names[i] ? i : first.value(key, i);
            if (key != m_names[i] && !first.contains(key))
                first.insert(key, i);
        }
    }
    writeMeta();
    return Built::Ok;
}

void TaskFile::writeMeta()
{
    m_store.meta.clear();
    QDataStream d(&m_store.meta, QIODevice::WriteOnly);
    d.setVersion(QDataStream::Qt_6_5);
    d << m_name << m_names << m_nameInternal << m_nameBg << m_nameCount << m_nameTotal << m_nameFamily << m_rowKeys << m_internalSlices << m_pieceCount
      << m_tmin << m_tmax;
}

bool TaskFile::readMeta()
{
    QDataStream d(m_store.meta);
    d.setVersion(QDataStream::Qt_6_5);
    d >> m_name >> m_names >> m_nameInternal >> m_nameBg >> m_nameCount >> m_nameTotal >> m_nameFamily >> m_rowKeys >> m_internalSlices >> m_pieceCount
      >> m_tmin >> m_tmax;
    const qsizetype names = m_names.size();
    if (d.status() != QDataStream::Ok || m_rowKeys.size() + 1 != m_store.rowStart.size() || m_nameInternal.size() != names || m_nameBg.size() != names
        || m_nameCount.size() != names || m_nameTotal.size() != names || m_nameFamily.size() != names) {
        unload();
        return false;
    }
    m_rows.clear();
    m_rowIndex.clear();
    m_rowLoc.clear();
    m_rowWorker.clear();
    m_rowLabels.clear();
    QSet<int> locs;
    for (int r = 0; r < m_rowKeys.size(); ++r) {
        const quint32 key = m_rowKeys[r];
        const int loc = int(key >> 16), worker = int(key & 0xFFFF);
        locs.insert(loc);
        m_rowIndex.insert(key, r);
        m_rowLoc.append(loc);
        m_rowWorker.append(worker);
        // worker 65535: a thread that is no worker of HPX (the parcel is handled there, for example by the thread of the MPI progress)
        m_rowLabels.append(worker == kOtherThread ? QStringLiteral("L%1 other").arg(loc) : QStringLiteral("L%1 w%2").arg(loc).arg(worker));
        m_rows.append(SliceRow{m_store.slices.begin() + m_store.rowStart[r], m_store.slices.begin() + m_store.rowStart[r + 1]});
    }
    m_sliceCount = int(m_store.slices.size());
    m_taskCount = int(m_store.tasks.size());
    m_localities = int(locs.size());
    return true;
}

template <typename F>
void TaskFile::eachHandover(double a, double b, bool wholeLine, F f) const
{
    std::vector<char> ours(static_cast<size_t>(m_names.size()));      // a task of the program: not HPX itself, not the driver hpx_main
    for (int n = 0; n < m_names.size(); ++n)
        ours[size_t(n)] = !isDriver(n) && !(m_hideInternal && m_nameInternal.value(n) != 0);
    // of a line the part from the producer to the consumer counts, else only the time of the consumer
    auto inside = [&](double from, double to) { return to >= a && (wholeLine ? from : to) <= b; };
    for (const TaskRecord &c : m_store.tasks) {
        if (c.parentIndex == TaskStore::kNone || c.t0 < a || (!wholeLine && c.t0 > b) || !ours[size_t(c.name)])
            continue;
        const TaskRecord &p = m_store.tasks[c.parentIndex];
        if (!ours[size_t(p.name)] || m_rowLoc[p.lastRow] != m_rowLoc[c.firstRow] || !inside(p.t1, c.t0))
            continue;
        if (!f(m_rowLoc[c.firstRow], m_rowWorker[p.lastRow], m_rowWorker[c.firstRow], p.t1, c.t0, false))
            return;
    }
    for (const TaskWake &w : m_store.wakes)
        if (inside(w.t0, w.t1) && !f(w.loc, w.from, w.to, w.t0, w.t1, true))
            return;
}

QVariantMap TaskFile::wakeInto(int row, double t0) const
{
    QVariantMap out;
    if (row < 0 || row >= m_rowLoc.size())
        return out;
    for (const TaskWake &w : m_store.wakes)
        if (w.loc == m_rowLoc[row] && w.to == m_rowWorker[row] && std::abs(w.t1 - t0) < 2.0) {
            out["from"] = w.from;
            out["set"] = w.t0;
            return out;
        }
    return out;
}

QVector<double> TaskFile::handoverLines(double a, double b, int limit) const
{
    QVector<double> out;
    qint64 count = 0, k = 0;
    eachHandover(a, b, true, [&](int, int, int, double, double, bool) { return ++count, true; });
    eachHandover(a, b, true, [&](int loc, int from, int to, double tFrom, double t, bool wake) {
        const qint64 n = k++;
        if (count > limit && n * limit / count == (n - 1) * limit / count && n > 0)       // of too many every so many-th one
            return true;
        const int fr = m_rowIndex.value((quint32(loc) << 16) | quint32(from & 0xFFFF), -1);
        const int tr = m_rowIndex.value((quint32(loc) << 16) | quint32(to & 0xFFFF), -1);
        if (fr >= 0 && tr >= 0)
            out << loc << fr << tr << tFrom << t << (wake ? 1 : 0);
        return true;
    });
    return out;
}

QVector<double> TaskFile::handoverTotals(double a, double b) const
{
    QMap<int, QPair<double, double>> perLoc;
    eachHandover(a, b, false, [&](int loc, int from, int to, double, double, bool) {
        auto &e = perLoc[loc];
        e.first += 1;
        e.second += from != to ? 1 : 0;
        return true;
    });
    QVector<double> out;
    for (auto it = perLoc.constBegin(); it != perLoc.constEnd(); ++it)
        out << it.key() << it.value().first << it.value().second;
    return out;
}

QVariantMap TaskFile::handoverMatrix(int loc, double a, double b) const
{
    QVector<int> workers;
    for (int r = 0; r < m_rows.size(); ++r)
        if (m_rowLoc[r] == loc)
            workers << m_rowWorker[r];
    std::sort(workers.begin(), workers.end());
    const int n = int(workers.size());
    QVector<double> counts(n * n, 0.0);
    eachHandover(a, b, false, [&](int l, int from, int to, double, double, bool) {
        if (l == loc) {
            const int i = int(std::lower_bound(workers.begin(), workers.end(), from) - workers.begin());
            const int j = int(std::lower_bound(workers.begin(), workers.end(), to) - workers.begin());
            if (i < n && j < n)
                counts[i * n + j] += 1;
        }
        return true;
    });
    QVariantList w;
    for (int x : std::as_const(workers))
        w << x;
    QVariantMap out;
    out["workers"] = w;
    out["counts"] = QVariant::fromValue(counts);
    return out;
}

void TaskFile::setShowBackground(bool show)
{
    if (show == m_showBackground)
        return;
    m_showBackground = show;
    emit filterChanged();
}

void TaskFile::setHideInternal(bool hide)
{
    if (hide == m_hideInternal)
        return;
    m_hideInternal = hide;
    emit filterChanged();
}

QVariantMap TaskFile::criticalChain() const { return chainIn(-1e300, 1e300); }

QVariantMap TaskFile::chainIn(double winA, double winB) const
{
    // what is needed of a task: for the whole run it is in the store, for a part of the run only the slices inside it count
    struct T
    {
        double t0 = 1e300, t1 = -1e300, run = 0;
        qint32 row = -1, name = -1;
    };
    QVariantMap out;
    const Span<TaskRecord> &all = m_store.tasks;
    const bool whole = winA <= m_tmin && winB >= m_tmax;
    // the tasks of the part get numbers without holes: a bit for every task, and how many are set before each 64 of them
    std::vector<quint64> bits;
    std::vector<quint32> before, members;
    std::vector<T> part;
    bool anyParent = false;
    auto has = [&](quint32 t) { return whole || (bits[t >> 6] >> (t & 63) & 1); };
    auto number = [&](quint32 t) { return whole ? t : before[t >> 6] + quint32(qPopulationCount(bits[t >> 6] & ((quint64(1) << (t & 63)) - 1))); };
    if (whole) {
        for (const TaskRecord &t : all)
            anyParent = anyParent || t.parent != 0;
    } else {
        bits.assign(size_t(all.size() / 64 + 1), 0);
        before.assign(bits.size(), 0);
        for (const SliceRow &v : std::as_const(m_rows))
            for (const Slice &s : v)
                if (s.t0 >= winA && s.t1 <= winB)
                    bits[s.task >> 6] |= quint64(1) << (s.task & 63);
        quint32 n = 0;
        for (size_t i = 0; i < bits.size(); ++i) {
            before[i] = n;
            n += quint32(qPopulationCount(bits[i]));
        }
        part.resize(n);
        members.resize(n);
        for (int r = 0; r < m_rows.size(); ++r)
            for (const Slice &s : m_rows[r]) {
                if (s.t0 < winA || s.t1 > winB)
                    continue;
                const quint32 k = number(s.task);
                T &t = part[k];
                members[k] = s.task;
                if (s.t0 < t.t0)
                    t.row = r;
                t.t0 = std::min(t.t0, s.t0);
                t.t1 = std::max(t.t1, s.t1);
                t.run += std::max(0.0f, s.excl);
                if (t.name < 0)
                    t.name = s.name;
                anyParent = anyParent || all[s.task].parent != 0;
            }
    }
    if (!anyParent)
        return out;
    const quint32 count = whole ? quint32(all.size()) : quint32(part.size());
    auto task = [&](quint32 k) -> T {
        if (!whole)
            return part[k];
        const TaskRecord &t = all[k];
        return {t.t0, t.t1, t.run, t.firstRow, m_store.slices[t.first].name};
    };
    auto record = [&](quint32 k) -> const TaskRecord & { return all[whole ? k : members[k]]; };
    auto parentOf = [&](quint32 k) {
        const quint32 p = record(k).parentIndex;
        return p != TaskStore::kNone && has(p) ? number(p) : TaskStore::kNone;
    };
    // the chain with the most running time: for every task the time of the tasks before it on its way back along "made by", plus
    // its own (the tasks of HPX itself count only when they are shown)
    // hpx_main only starts the work and waits for it: it is not part of the chain
    std::vector<char> leftOut(static_cast<size_t>(m_names.size()));
    for (int n = 0; n < m_names.size(); ++n)
        leftOut[size_t(n)] = (m_hideInternal && m_nameInternal.value(n) != 0) || isDriver(n);
    std::vector<double> cum(count, -1.0);        // -1: not known yet, -2: on the way that is being followed
    std::vector<quint32> path;
    quint32 tail = TaskStore::kNone;
    double best = -1;
    for (quint32 i = 0; i < count; ++i) {
        path.clear();
        quint32 k = i;
        while (k != TaskStore::kNone && cum[k] == -1.0) {
            cum[k] = -2;
            path.push_back(k);
            k = parentOf(k);
        }
        double base = k != TaskStore::kNone && cum[k] >= 0 ? cum[k] : 0.0;
        for (size_t n = path.size(); n-- > 0;) {
            const T t = task(path[n]);
            base += leftOut[size_t(t.name)] ? 0.0 : t.run;
            cum[path[n]] = base;
        }
        if (cum[i] > best) {
            best = cum[i];
            tail = i;
        }
    }
    std::vector<quint32> chain;
    for (quint32 k = tail; k != TaskStore::kNone && cum[k] != -3 && chain.size() < 1000000; k = parentOf(k)) {
        cum[k] = -3;                             // seen
        chain.push_back(k);
    }
    if (chain.size() < 2)
        return out;
    // the slices of the chain, and the time in which at least one task of it ran
    // (a slice that mostly holds other tasks, like hpx_main waiting, is a container and is left out)
    std::vector<quint32> chainSlices;
    for (quint32 k : chain)
        for (quint32 i = record(k).first; i != TaskStore::kNone; i = m_store.slices[i].next)
            chainSlices.push_back(i);
    std::sort(chainSlices.begin(), chainSlices.end());
    struct Piece
    {
        double row, t0, t1;
    };
    QVector<Piece> pieces;
    QHash<int, double> byName;
    double run = 0;
    for (quint32 i : chainSlices) {
        const Slice &s = m_store.slices[i];
        if (s.t0 >= winA && s.t1 <= winB && !skipped(s) && !isDriver(s.name) && s.excl >= 0.5 * (s.t1 - s.t0)) {
            pieces.append({double(m_store.rowOf(i)), s.t0, s.t1});
            byName[s.name] += s.excl;
            run += s.excl;
        }
    }
    if (pieces.size() < 4)             // two or three tasks are no chain
        return out;
    std::sort(pieces.begin(), pieces.end(), [](const Piece &x, const Piece &y) { return x.t0 < y.t0; });
    QVector<double> slices;
    for (const Piece &p : std::as_const(pieces))
        slices << p.row << p.t0 << p.t1;
    double start = 1e300, lastEnd = -1e300;           // from the first to the last task of the chain that is shown
    for (quint32 k : chain) {
        const T tt = task(k);
        if (leftOut[size_t(tt.name)])
            continue;
        start = std::min(start, tt.t0);
        lastEnd = std::max(lastEnd, tt.t1);
    }
    if (start > lastEnd)
        return out;
    QList<QPair<double, int>> names;
    for (auto it = byName.constBegin(); it != byName.constEnd(); ++it)
        names.append({it.value(), it.key()});
    std::sort(names.begin(), names.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
    QVariantList top;
    for (int k = 0; k < names.size() && k < 4; ++k)
        top.append(QVariantMap{{"name", m_names.value(names[k].second)}, {"us", names[k].first}});
    out["count"] = int(chain.size());
    out["spanUs"] = lastEnd - start;
    out["runUs"] = run;
    out["start"] = start;
    out["end"] = lastEnd;
    out["byName"] = top;
    // from one task of the chain to the next: when the one before ended, when the next was made, when it began, its row (a flat list of four)
    QVector<double> links;
    for (int i = int(chain.size()) - 1; i >= 1; --i) {
        const T child = task(chain[size_t(i - 1)]), parent = task(chain[size_t(i)]);
        if (!leftOut[size_t(child.name)] && !leftOut[size_t(parent.name)])
            links << parent.t1 << record(chain[size_t(i - 1)]).created << child.t0 << child.row;
    }
    out["links"] = QVariant::fromValue(links);
    out["slices"] = QVariant::fromValue(slices);
    return out;
}

QVector<int> TaskFile::parcelRows(const QString &id) const
{
    QVector<int> out{-1, -1};
    TaskParcel key = {};
    parcelKey(id.toLatin1().constData(), key.hi, key.lo);
    const TaskParcel *it = std::lower_bound(m_store.parcels.begin(), m_store.parcels.end(), key);
    if (it == m_store.parcels.end() || key < *it)
        return out;
    if (it->sendLoc >= 0)
        out[0] = m_rowIndex.value((quint32(it->sendLoc) << 16) | quint32(it->sendWorker & 0xFFFF), -1);
    if (it->recvLoc >= 0)
        out[1] = m_rowIndex.value((quint32(it->recvLoc) << 16) | quint32(it->recvWorker & 0xFFFF), -1);
    return out;
}

QVector<int> TaskFile::rowsOf(int loc) const
{
    QVector<int> out;
    for (int r = 0; r < m_rows.size() && r < m_rowLoc.size(); ++r)
        if (m_rowLoc[r] == loc)
            out << r;
    return out;
}

bool TaskFile::hasLocality(int loc) const
{
    return m_rowLoc.size() == m_rows.size() && m_rowLoc.contains(loc);
}

QVector<double> TaskFile::utilization(int loc, double a, double b, int bins) const
{
    QVector<double> out;
    if (bins <= 0 || b <= a)
        return out;
    int workers = 0;
    QVector<double> busy(bins, 0.0);
    const double width = (b - a) / bins;
    for (int r = 0; r < m_rows.size(); ++r) {
        if (m_rowLoc[r] != loc || !isWorker(r))
            continue;
        ++workers;
        const SliceRow &v = m_rows[r];
        int i = int(std::lower_bound(v.begin(), v.end(), a, [](const Slice &s, double t) { return s.t0 < t; }) - v.begin());
        i = std::max(0, i - 64);
        double covered = a;                    // nested slices (a task that runs another one) count once
        for (; i < v.size() && v[i].t0 < b; ++i) {
            if (skipped(v[i]))
                continue;
            const double t0 = std::max({v[i].t0, covered, a}), t1 = std::min(v[i].t1, b);
            covered = std::max(covered, v[i].t1);
            if (t1 <= t0)
                continue;
            const double share = v[i].share();
            int k = std::clamp(int((t0 - a) / width), 0, bins - 1);
            for (double t = t0; t < t1 && k < bins; ++k) {
                const double e = std::min(t1, a + (k + 1) * width);
                busy[k] += share * (e - t);
                t = e;
            }
        }
    }
    if (workers == 0)
        return out;
    out.resize(bins);
    for (int k = 0; k < bins; ++k)
        out[k] = std::min(1.0, busy[k] / (width * workers));
    return out;
}

QVector<double> TaskFile::spans(int row, double a, double b, double usPerPx) const
{
    QVector<double> out;
    if (row < 0 || row >= m_rows.size())
        return out;
    const SliceRow &v = m_rows[row];
    // first slice that starts at or after a, and a few before it: an outer task can start earlier and end inside the window
    int i = int(std::lower_bound(v.begin(), v.end(), a, [](const Slice &s, double t) { return s.t0 < t; }) - v.begin());
    i = std::max(0, i - 64);
    double cs = 0, ce = 0, busy = 0;
    int cn = 0, cname = 0;
    QHash<int, double> inSpan;                    // time of every name in the span that is built
    auto flush = [&] {
        if (cn) {
            int dominant = cname;
            if (cname < 0) {                      // several names: the one with the most time
                double best = -1;
                for (auto it = inSpan.constBegin(); it != inSpan.constEnd(); ++it)
                    if (it.value() > best || (it.value() == best && it.key() < dominant)) {    // equal: always the same one
                        best = it.value();
                        dominant = it.key();
                    }
            }
            out << cs << ce << double(dominant) << double(cn) << (ce > cs ? std::min(1.0, busy / (ce - cs)) : 1.0)
                << double(inSpan.size() > 1 ? 1 : 0);
            cn = 0;
            busy = 0;
            inSpan.clear();
        }
    };
    for (; i < v.size() && v[i].t0 <= b; ++i) {
        const Slice &s = v[i];
        if (s.t1 < a || skipped(s))
            continue;
        // merge what is smaller than a pixel and touches the span before it, and slices with the same name
        if (cn && s.t0 - ce < usPerPx && ((s.t1 - s.t0) < usPerPx || (ce - cs) < usPerPx || s.name == cname)) {
            if (s.name != cname)
                cname = -1;
            ce = std::max(ce, s.t1);
            ++cn;
            busy += s.ran();
            inSpan[s.name] += s.ran();
        } else {
            flush();
            cs = s.t0;
            ce = s.t1;
            cname = s.name;
            cn = 1;
            busy = s.ran();
            inSpan[s.name] = s.ran();
        }
    }
    flush();
    return out;
}

QVariantMap TaskFile::sliceAt(int row, double at, double tolerance) const
{
    QVariantMap m;
    if (row < 0 || row >= m_rows.size())
        return m;
    const SliceRow &v = m_rows[row];
    int i = int(std::lower_bound(v.begin(), v.end(), at - tolerance, [](const Slice &s, double x) { return s.t0 < x; }) - v.begin());
    i = std::max(0, i - 64);
    int best = -1;
    double bestDist = 1e300, bestDur = 1e300;
    for (; i < v.size() && v[i].t0 <= at + tolerance; ++i) {
        const Slice &s = v[i];
        if (skipped(s))
            continue;
        const double dist = at < s.t0 ? s.t0 - at : (at > s.t1 ? at - s.t1 : 0.0);
        if (dist > tolerance)
            continue;
        const double dur = s.t1 - s.t0;
        if (dist < bestDist - 1e-9 || (dist <= bestDist + 1e-9 && dur < bestDur)) {    // the one under the mouse, the inner of nested ones
            best = i;
            bestDist = dist;
            bestDur = dur;
        }
    }
    if (best < 0)
        return m;
    const Slice &s = v[best];
    static const char *const ends[] = {"finished", "yielded", "suspended"};
    m["name"] = m_names.value(s.name);
    const TaskRecord &t = m_store.tasks[s.task];
    m["task"] = QString::number(t.id);
    m["parent"] = t.parent ? QString::number(t.parent) : QString();
    m["t0"] = s.t0;
    m["t1"] = s.t1;
    m["created"] = t.created;
    m["end"] = QString::fromLatin1(ends[s.end % 3]);
    m["pieces"] = double(s.pieces);
    m["gap"] = double(s.gap);
    m["row"] = row;
    m["index"] = best;
    return m;
}

QVariantList TaskFile::slicesOf(const QString &taskText) const
{
    QVariantList out;
    const quint32 task = m_store.indexOf(taskText.toULongLong());
    if (task == TaskStore::kNone)
        return out;
    int row = -1;
    for (quint32 i = m_store.tasks[task].first; i != TaskStore::kNone; i = m_store.slices[i].next) {
        const Slice &s = m_store.slices[i];
        const int r = m_store.rowOf(i);
        if (r != row && out.size() >= 200)
            break;
        row = r;
        QVariantMap m;
        m["row"] = r;
        m["t0"] = s.t0;
        m["t1"] = s.t1;
        m["end"] = int(s.end);
        out.append(m);
    }
    return out;
}

QString TaskFile::nameOfTask(const QString &taskText) const
{
    const quint32 task = m_store.indexOf(taskText.toULongLong());
    return task == TaskStore::kNone ? QString() : m_names.value(m_store.slices[m_store.tasks[task].first].name);
}

QVariantMap TaskFile::relatives(const QString &taskText) const
{
    QVariantMap m;
    const quint32 task = m_store.indexOf(taskText.toULongLong());
    std::vector<quint32> children;                 // their first slices
    quint64 parent = 0;
    if (task != TaskStore::kNone) {
        parent = m_store.tasks[task].parent;
        for (const TaskRecord &t : m_store.tasks)
            if (t.parentIndex == task)
                children.push_back(t.first);
        std::sort(children.begin(), children.end());
    }
    QVariantList list;
    for (size_t k = 0; k < children.size() && k < 200; ++k) {
        const Slice &s = m_store.slices[children[k]];
        QVariantMap c;
        c["task"] = QString::number(m_store.tasks[s.task].id);
        c["name"] = m_names.value(s.name);
        c["t0"] = s.t0;
        list.append(c);
    }
    m["parent"] = parent ? QString::number(parent) : QString();
    m["parentName"] = parent ? nameOfTask(QString::number(parent)) : QString();
    m["children"] = list;
    m["childCount"] = int(children.size());
    return m;
}

QVariantList TaskFile::topNames(int limit) const
{
    QVector<int> order(m_names.size());
    for (int i = 0; i < order.size(); ++i)
        order[i] = i;
    std::sort(order.begin(), order.end(), [this](int a, int b) { return m_nameTotal[a] > m_nameTotal[b]; });
    QVariantList out;
    if (m_hideInternal)
        order.erase(std::remove_if(order.begin(), order.end(), [this](int n) { return m_nameBg.value(n) == 0 && m_nameInternal.value(n) != 0; }), order.end());
    if (!m_showBackground)
        order.erase(std::remove_if(order.begin(), order.end(), [this](int n) { return m_nameBg.value(n) != 0; }), order.end());
    for (int k = 0; k < order.size() && k < limit; ++k) {
        QVariantMap m;
        m["index"] = order[k];
        m["name"] = m_names[order[k]];
        m["count"] = m_nameCount[order[k]];
        m["total"] = m_nameTotal[order[k]];
        out.append(m);
    }
    return out;
}

QVector<double> TaskFile::dependencies(double a, double b, int limit) const
{
    QVector<double> out;
    // sorted by the time of the producer; a consumer comes later, so the window is searched from a bit before a
    for (int i = 0; i < m_store.deps.size() && out.size() / 4 < limit; ++i) {
        const TaskDep &d = m_store.deps[i];
        if (d.tFrom > b)
            break;
        if (d.tTo < a)
            continue;
        out << d.fromRow << d.toRow << d.tFrom << d.tTo;
    }
    return out;
}
