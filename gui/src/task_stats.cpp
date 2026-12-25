#include "task_file.h"

#include <QHash>
#include <QMap>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <vector>

// nameStats(), durationHistogram() and taskInfo(): the numbers behind the table of task names and the page of one task.
// Everything is read from the slices of the task file: a slice is one time a task ran on a worker thread; a task that ended a slice
// suspended or yielded and went on in a later slice (maybe on another thread), the time between is its pause.

namespace {

double quantile(QVector<double> &v, double q)
{
    if (v.isEmpty())
        return 0;
    const auto at = v.begin() + std::min<qsizetype>(v.size() - 1, qsizetype(q * v.size()));
    std::nth_element(v.begin(), at, v.end());
    return *at;
}

struct Piece
{
    double t0, t1;
    qint32 row;
    quint8 end;
    double ran;
};

} // namespace

// the numbers of the names in [a, b]: slices that start inside
struct TaskFile::NameData
{
    QVector<double> run, wait, pause;
    double total = 0;
    int tasks = 0, moved = 0;
};

void TaskFile::collectNames(double a, double b, QHash<qint32, NameData> &out, int only) const
{
    struct Part                                          // a slice of a task that has more than one
    {
        double t0, t1, ran;
        quint32 task;
        qint32 row, name;
        quint8 end;
    };
    std::vector<Part> parts;
    auto want = [only](qint32 name) { return only < 0 || name == only; };
    for (int r = 0; r < m_rows.size(); ++r)
        for (const Slice &s : m_rows[r]) {
            if (s.t1 <= a || s.t0 >= b || skipped(s))
                continue;
            const TaskRecord &t = m_store.tasks[s.task];
            const bool single = s.next == TaskStore::kNone && &m_store.slices[t.first] == &s;
            if (!single)
                parts.push_back({s.t0, s.t1, s.ran(), s.task, qint32(r), s.name, quint8(s.end)});
            if (!want(s.name))
                continue;
            NameData &d = out[s.name];
            d.run.append(s.ran());
            d.total += s.ran();
            if (single) {
                ++d.tasks;
                if (t.created >= 0)
                    d.wait.append(std::max(0.0, s.t0 - t.created));
            }
        }
    std::sort(parts.begin(), parts.end(), [](const Part &x, const Part &y) {
        return x.task != y.task ? x.task < y.task : x.t0 != y.t0 ? x.t0 < y.t0 : x.row < y.row;
    });
    for (size_t i = 0; i < parts.size();) {              // one task after the other
        size_t end = i, lowest = i;
        for (; end < parts.size() && parts[end].task == parts[i].task; ++end)
            if (parts[end].row < parts[lowest].row)
                lowest = end;
        if (want(parts[lowest].name))
            ++out[parts[lowest].name].tasks;
        if (want(parts[i].name)) {
            NameData &d = out[parts[i].name];
            const double created = m_store.tasks[parts[i].task].created;
            if (created >= 0)
                d.wait.append(std::max(0.0, parts[i].t0 - created));
            for (size_t k = i + 1; k < end; ++k) {
                const Part &prev = parts[k - 1], &next = parts[k];
                if (prev.end == 0 || next.t0 <= prev.t1)        // nested or finished: no pause
                    continue;
                d.pause.append(next.t0 - prev.t1);
                d.moved += next.row != prev.row;
            }
        }
        i = end;
    }
}

QVariantList TaskFile::nameStats(double a, double b) const
{
    QVariantList out;
    QHash<qint32, NameData> data;
    collectNames(a, b, data);
    QList<QPair<double, qint32>> order;
    for (auto d = data.constBegin(); d != data.constEnd(); ++d)
        order.append({d->total, d.key()});
    std::sort(order.begin(), order.end(), [](const auto &x, const auto &y) { return x.first > y.first; });
    for (const auto &o : std::as_const(order)) {
        if (out.size() >= 200)
            break;
        NameData &d = data[o.second];
        QVariantMap m;
        m["index"] = o.second;
        m["name"] = m_names.value(o.second);
        m["count"] = int(d.run.size());
        m["tasks"] = d.tasks;
        m["total"] = d.total;
        m["mean"] = d.run.isEmpty() ? 0.0 : d.total / d.run.size();
        m["p50"] = quantile(d.run, 0.5);
        m["p90"] = quantile(d.run, 0.9);
        m["max"] = d.run.isEmpty() ? 0.0 : *std::max_element(d.run.begin(), d.run.end());
        m["waitP50"] = quantile(d.wait, 0.5);
        m["waitP90"] = quantile(d.wait, 0.9);
        m["pauses"] = int(d.pause.size());
        m["pauseTotal"] = std::accumulate(d.pause.begin(), d.pause.end(), 0.0);
        m["pauseP50"] = quantile(d.pause, 0.5);
        m["pauseMax"] = d.pause.isEmpty() ? 0.0 : *std::max_element(d.pause.begin(), d.pause.end());
        m["moved"] = d.moved;
        out.append(m);
    }
    return out;
}

// counts in logarithmic bins, four per decade from 1 us: bin k holds 10^(k/4) us <= x < 10^((k+1)/4) us, 33 bins up to 100 s
QVector<double> TaskFile::durationHistogram(int name, double a, double b, const QString &what) const
{
    QVector<double> counts(33, 0.0);
    QHash<qint32, NameData> data;
    collectNames(a, b, data, name);
    const auto it = data.constFind(name);
    if (it == data.constEnd())
        return counts;
    const QVector<double> &v = what == QLatin1String("wait") ? it->wait : what == QLatin1String("pause") ? it->pause : it->run;
    for (double x : v)
        counts[std::clamp(int(std::floor(4 * std::log10(std::max(x, 1.0)))), 0, 32)] += 1;
    return counts;
}

// one task: its slices, what happened between them and around it
QVariantMap TaskFile::taskInfo(const QString &taskText) const
{
    QVariantMap out;
    const quint32 task = m_store.indexOf(taskText.toULongLong());
    if (task == TaskStore::kNone)
        return out;
    QVector<Piece> ps;
    const double created = m_store.tasks[task].created;
    const quint64 parent = m_store.tasks[task].parent;
    qint32 name = -1;
    for (quint32 i = m_store.tasks[task].first; i != TaskStore::kNone; i = m_store.slices[i].next) {
        const Slice &s = m_store.slices[i];
        ps.append({s.t0, s.t1, qint32(m_store.rowOf(i)), quint8(s.end), s.ran()});
        if (name < 0 || s.t0 < ps.first().t0)
            name = s.name;
    }
    if (ps.isEmpty())
        return out;
    std::sort(ps.begin(), ps.end(), [](const Piece &x, const Piece &y) { return x.t0 < y.t0; });
    double run = 0;
    for (const Piece &p : std::as_const(ps))
        run += p.ran;
    QVariantList pauses;
    double pauseTotal = 0;
    int moved = 0;
    for (int k = 1; k < ps.size(); ++k) {
        const Piece &prev = ps[k - 1], &next = ps[k];
        if (prev.end == 0 || next.t0 <= prev.t1)
            continue;
        QVariantMap m;
        m["from"] = prev.t1;
        m["to"] = next.t0;
        m["dur"] = next.t0 - prev.t1;
        m["rowFrom"] = prev.row;
        m["rowTo"] = next.row;
        m["why"] = prev.end == 1 ? QStringLiteral("yielded") : QStringLiteral("suspended");
        pauseTotal += next.t0 - prev.t1;
        moved += next.row != prev.row;
        if (pauses.size() >= 100)
            continue;
        const QVariantMap w = wakeInto(next.row, next.t0);
        if (!w.isEmpty())
            m["wake"] = w;
        pauses.append(m);
    }
    out["task"] = taskText;
    out["name"] = m_names.value(name);
    out["nameIndex"] = name;
    out["created"] = created;
    out["start"] = ps.first().t0;
    out["end"] = ps.last().t1;
    out["wait"] = created >= 0 ? std::max(0.0, ps.first().t0 - created) : -1.0;
    out["run"] = run;
    out["slices"] = int(ps.size());
    out["pauses"] = pauses;
    out["pauseTotal"] = pauseTotal;
    out["moved"] = moved;
    out["row"] = ps.first().row;
    out["parent"] = parent ? QString::number(parent) : QString();
    out["parentName"] = parent ? nameOfTask(QString::number(parent)) : QString();
    out["childCount"] = relatives(taskText).value(QStringLiteral("childCount"));
    return out;
}

// ---- load per worker thread --------------------------------------------------------------------------------------------------

QVariantMap TaskFile::workerLoad(double a, double b) const
{
    QVariantMap out;
    if (!m_loaded || b <= a)
        return out;
    QVariantList rows;
    for (int r = 0; r < m_rows.size(); ++r) {
        if (!isWorker(r))
            continue;
        double sum = 0;
        for (const Slice &s : m_rows[r]) {
            if (s.t1 <= a || s.t0 >= b || skipped(s) || isDriver(s.name))
                continue;
            const double len = s.t1 - s.t0;
            if (len <= 0)
                continue;
            const double ov = std::min(s.t1, b) - std::max(s.t0, a);
            sum += std::min<double>(s.excl, len) * ov / len;
        }
        const int loc = r < m_rowLoc.size() ? m_rowLoc[r] : 0;
        QVariantMap m;
        m["row"] = r;
        m["loc"] = loc;
        m["worker"] = r < m_rowWorker.size() ? m_rowWorker[r] : r;
        m["busy"] = sum;
        rows.append(m);
    }
    out["rows"] = rows;
    out["window"] = b - a;
    return out;
}

QVariantList TaskFile::namePrefixes() const
{
    QVariantList out;
    if (!m_loaded)
        return out;
    struct P { double t0 = 1e300, t1 = 0, work = 0; };
    QMap<QString, P> by;
    double total = 0;
    for (const auto &row : m_rows)
        for (const Slice &s : row) {
            if (skipped(s) || isDriver(s.name) || s.name < 0)
                continue;
            const QString &n = m_names.value(s.name);
            total += s.excl;
            const int k = n.indexOf(QLatin1Char('_'));
            if (k < 1 || k > 8 || n.startsWith(QLatin1Char('<')) || n.contains(QLatin1Char(' ')) || n.contains(QLatin1Char('/')))
                continue;
            P &p = by[n.left(k)];
            p.t0 = std::min(p.t0, s.t0);
            p.t1 = std::max(p.t1, s.t1);
            p.work += s.excl;
        }
    QVector<QPair<double, QString>> keep;
    for (auto it = by.constBegin(); it != by.constEnd(); ++it)
        if (total > 0 && it->work >= 0.03 * total)
            keep.append({it->t0, it.key()});
    if (keep.size() < 2 || keep.size() > 12)
        return out;
    std::sort(keep.begin(), keep.end());
    for (const auto &k : std::as_const(keep)) {
        const P &p = by[k.second];
        out.append(QVariantMap{{"prefix", k.second}, {"from", p.t0}, {"to", p.t1}, {"work", p.work}});
    }
    return out;
}

QVariantMap TaskFile::memoryHome(double a, double b, int group) const
{
    QVariantMap out;
    if (!m_loaded || m_tileHome.isEmpty() || group <= 0 || b <= a)
        return out;
    // the kernel and the tile of a task from its name: <prefix>_<kernel>_<row>_<col>_<step>
    enum { Potrf, Trsm, Syrk, Gemm };
    struct Parsed { int kind = -1, m = 0, n = 0, k = 0; };
    QVector<Parsed> parsed(m_names.size());
    bool any = false;
    for (int i = 0; i < m_names.size(); ++i) {
        const QStringList p = m_names[i].split(QLatin1Char('_'));
        if (p.size() < 5)
            continue;
        const QString &kind = p[p.size() - 4];
        Parsed x;
        x.kind = kind == QLatin1String("potrf") ? Potrf : kind == QLatin1String("trsm") ? Trsm : kind == QLatin1String("syrk") ? Syrk : kind == QLatin1String("gemm") ? Gemm : -1;
        bool o1, o2, o3;
        x.m = p[p.size() - 3].toInt(&o1);
        x.n = p[p.size() - 2].toInt(&o2);
        x.k = p[p.size() - 1].toInt(&o3);
        if (x.kind >= 0 && o1 && o2 && o3) {
            parsed[i] = x;
            any = true;
        }
    }
    if (!any)
        return out;
    int nDom = 0;
    for (int w : m_tileHome)
        nDom = std::max(nDom, w / group + 1);
    for (int w : m_rowWorker)
        if (w != kOtherThread)
            nDom = std::max(nDom, w / group + 1);
    QVector<double> matrix(nDom * nDom, 0.0), home(nDom, 0.0), all(nDom, 0.0);
    QVector<QVector<double>> gemmTimes(4);
    long local = 0, total = 0, tasksSeen = 0;
    for (int r = 0; r < m_rows.size(); ++r) {
        if (!isWorker(r))
            continue;
        const int dom = (r < m_rowWorker.size() ? m_rowWorker[r] : r) / group;
        for (const Slice &s : m_rows[r]) {
            if (s.t0 < a || s.t0 >= b || skipped(s) || s.name < 0 || s.name >= parsed.size() || parsed[s.name].kind < 0)
                continue;
            const Parsed &x = parsed[s.name];
            QVector<QPair<int, int>> tiles;
            switch (x.kind) {
            case Potrf: tiles = {{x.k, x.k}}; break;
            case Trsm: tiles = {{x.k, x.k}, {x.m, x.k}}; break;
            case Syrk: tiles = {{x.m, x.k}, {x.m, x.m}}; break;
            default: tiles = {{x.m, x.k}, {x.n, x.k}, {x.m, x.n}}; break;
            }
            int here = 0;
            for (const auto &t : tiles) {
                const int w = m_tileHome.value(quint32(t.first) << 16 | quint32(t.second), -1);
                if (w < 0)
                    continue;
                const int hd = w / group;
                matrix[dom * nDom + hd] += 1;
                all[dom] += 1;
                ++total;
                if (hd == dom) {
                    home[dom] += 1;
                    ++local;
                    ++here;
                }
            }
            ++tasksSeen;
            if (x.kind == Gemm && here <= 3)
                gemmTimes[here].append(s.t1 - s.t0);
        }
    }
    if (total == 0)
        return out;
    QVariantList mat, doms, gemm;
    for (double v : matrix)
        mat.append(v);
    for (int d = 0; d < nDom; ++d) {
        QVariantMap m;
        m["dom"] = d;
        m["home"] = home[d];
        m["all"] = all[d];
        m["first"] = d * group;
        m["last"] = d * group + group - 1;
        doms.append(m);
    }
    for (int i = 0; i < 4; ++i) {
        QVector<double> &v = gemmTimes[i];
        QVariantMap m;
        m["local"] = i;
        m["n"] = int(v.size());
        if (!v.isEmpty()) {
            std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
            m["median"] = v[v.size() / 2];
        }
        gemm.append(m);
    }
    out["ok"] = true;
    out["local"] = double(local);
    out["total"] = double(total);
    out["tasks"] = double(tasksSeen);
    out["domains"] = nDom;
    out["matrix"] = mat;
    out["perDomain"] = doms;
    out["gemm"] = gemm;
    return out;
}
