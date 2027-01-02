#include "core/io/AtomicFileWriter.h"
#include "TextMarks.h"
#include "AppPaths.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <limits>
#include <utility>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <mutex>

namespace litetext {
namespace {
constexpr qsizetype maxFileBytes=64*1024*1024;
constexpr int maxSteps=64;
constexpr qsizetype maxCost=4096;
void append(TextMarks::Spans& out,qint64 start,qint64 end,TextMarks::Style style) {
    if (end<=start || style==TextMarks::Style{}) return;
    if (!out.isEmpty() && out.last().end==start && out.last().style==style)
        out.last().end=end;
    else out.append({start,end,style});
}
}

bool TextMarks::covers(const QVector<Range>& ranges,Attribute flag) const {
    if (ranges.isEmpty()) return false;
    for (const auto& [a,b]:ranges) {
        auto it=std::lower_bound(m_spans.cbegin(),m_spans.cend(),a,
            [](const Span& span,qint64 p){ return span.end<=p; });
        auto pos=a;
        while (pos<b) {
            if (it==m_spans.cend() || it->start>pos || !(it->style.flags&flag)) return false;
            pos=it->end;
            ++it;
        }
    }
    return true;
}

bool TextMarks::apply(QVector<Range> ranges,Attribute attribute,int color,int step) {
    ranges.removeIf([](const Range& r) { return r.first < 0 || r.second <= r.first; });
    if (ranges.isEmpty()) return false;
    const bool shouldRemove=attribute>=Bold && attribute!=Clear && covers(ranges,attribute);
    std::sort(ranges.begin(),ranges.end());
    // 合并重叠选区后按左右边界扫描，保留选区内其它独立属性。
    QVector<Range> merged;
    for (const auto& range:std::as_const(ranges)) {
        if (!merged.isEmpty() && merged.last().second>=range.first)
            merged.last().second=std::max(merged.last().second,range.second);
        else merged.append(range);
    }
    Spans next;
    qsizetype i=0,j=0;
    qint64 pos=0;
    while (i<m_spans.size() || j<merged.size()) {
        const auto* span=i<m_spans.size()?&m_spans.at(i):nullptr;
        const auto* range=j<merged.size()?&merged.at(j):nullptr;
        const bool styled=span && span->start<=pos;
        const bool selected=range && range->first<=pos;
        auto end=std::numeric_limits<qint64>::max();
        if (span) end=styled?span->end:span->start;
        if (range) end=std::min(end,selected?range->second:range->first);
        auto style=styled?span->style:Style{};
        if (selected) {
            if (attribute==Clear) style={};
            else if (attribute==Foreground) style.fore=color;
            else if (attribute==Background) style.back=color;
            else if (shouldRemove) style.flags &= ~attribute;
            else style.flags |= attribute;
        }
        append(next,pos,end,style);
        if (span && span->end==end) ++i;
        if (range && range->second==end) ++j;
        pos=end;
    }
    if (next==m_spans) return false;
    m_redo.clear();
    m_undo.append({step,m_spans,next});
    if (m_undo.size()>maxSteps) m_undo.removeFirst();
    m_spans=std::move(next);
    return true;
}

void TextMarks::recordBatch(int first,int end,const Spans& before) {
    if (first>=end || (before.isEmpty() && m_spans.isEmpty())) return;
    // 无论一组替换有多少原生动作，只保留起止两个隐式共享的快照。
    m_batches.insert(first,Change{end,before,m_spans});
    if (m_batches.size()>maxSteps) m_batches.erase(m_batches.begin());
}

void TextMarks::splice(qint64 start,qint64 length,bool insertion,int step,bool undo,bool redo,bool grouped) {
    if (!undo && !redo) {
        m_redo.clear();
        while (!m_batches.isEmpty() && m_batches.last().step>step) m_batches.erase(std::prev(m_batches.end()));
        while (!m_deleted.isEmpty() && m_deleted.lastKey()>step) m_deleted.erase(std::prev(m_deleted.end()));
        m_undoneInserts.clear();
        while (!m_undo.isEmpty() && m_undo.last().step>step) m_undo.removeLast();
    } else {
        auto it=std::as_const(m_batches).upperBound(step);
        if (it!=m_batches.cbegin() && step<(--it)->step) {
            if (undo && step==it.key()) m_spans=it->before;
            if (redo && step+1==it->step) m_spans=it->after;
            return;
        }
    }
    if (m_spans.isEmpty() && m_deleted.isEmpty() && m_undoneInserts.isEmpty()) return;
    // 被删除的标注与原生撤销动作一起恢复。选区外侧紧挨边界输入的文字不继承样式。
    Spans next;
    if (insertion) {
        // 替换的删除和插入可能同属一步，两个方向的记录不能相互遮挡。
        auto& history=redo?m_undoneInserts:m_deleted;
        auto it=history.find(step);
        bool restoring=false;
        Spans restore;
        if ((undo || redo) && it!=history.end() && it->cost>maxCost) {
            // 消费超限标记，防止分支编辑复用同一步号后继续丢失历史。
            history.erase(it);
            restoring=true;
        } else if ((undo || redo) && it!=history.end() && !it->entries.isEmpty()) {
            const auto& entry=it->entries.last();
            restoring=entry.start==start && entry.length==length;
            if (restoring) {
                it->cost-=1+entry.spans.size();
                restore=it->entries.takeLast().spans;
                if (it->entries.isEmpty()) history.erase(it);
            }
        }
        for (const auto& s:std::as_const(m_spans)) {
            if (s.start>=start) break;
            append(next,s.start,std::min(start,s.end),s.style);
            if (s.end>start && !restoring) append(next,start,start+length,s.style);
        }
        for (const auto& s:restore) append(next,s.start,s.end,s.style);
        for (const auto& s:std::as_const(m_spans))
            if (s.end>start) append(next,std::max(s.start,start)+length,s.end+length,s.style);
    } else {
        Spans removed;
        for (const auto& s:std::as_const(m_spans)) {
            append(next,s.start,std::min(start,s.end),s.style);
            if (!grouped) append(removed,std::max(s.start,start),std::min(s.end,start+length),s.style);
            append(next,std::max(s.start-length,start),s.end-length,s.style);
        }
        // 两段相同的样式可能在删除空隙后合并，撤销时须恢复未标注的空隙。
        const bool gap=std::any_of(next.cbegin(),next.cend(),[start](const Span& s) {
            return s.start<start && s.end>start;
        });
        auto& history=undo?m_undoneInserts:m_deleted;
        if (!grouped && removed.size()>=maxCost && !history.contains(step)) {
            // 单次大范围删除也可复用整组快照，避免为同一动作保留超限的逐段副本。
            const auto original=m_spans;
            m_spans=std::move(next);
            if (undo) {
                m_batches.insert(step,Change{step+1,m_spans,original});
                if (m_batches.size()>maxSteps) m_batches.erase(std::prev(m_batches.end()));
            } else recordBatch(step,step+1,original);
            return;
        }
        if (!grouped && (!removed.isEmpty() || gap || history.contains(step))) {
            // 撤销按步号倒序记录。整步超限时不保留残缺记录，避免恢复到错误的位置。
            auto& group=history[step];
            if (group.cost<=maxCost) {
                group.cost+=1+removed.size();
                if (group.cost<=maxCost)
                    group.entries.push_back({start,length,std::move(removed)});
                else group.entries={};
            }
            if (history.size()>maxSteps)
                history.erase(undo?std::prev(history.end()):history.begin());
        }
    }
    m_spans=std::move(next);
}

bool TextMarks::canStep(int step,bool redo) const {
    const auto& stack=redo?m_redo:m_undo;
    return !stack.isEmpty() && stack.last().step==step;
}

void TextMarks::move(int step,bool redo) {
    if (!canStep(step,redo)) return;
    auto& from=redo?m_redo:m_undo;
    auto& to=redo?m_undo:m_redo;
    to.append(from.takeLast());
    m_spans=redo?to.last().after:to.last().before;
}

void TextMarks::resetHistory() {
    m_batches.clear();
    m_undo.clear();
    m_redo.clear();
    m_deleted.clear();
    m_undoneInserts.clear();
}

void TextMarks::reset(Spans spans) {
    resetHistory();
    m_spans=std::move(spans);
}

QString TextMarks::storagePath(const QString& key) {
    const auto id=QCryptographicHash::hash(key.toUtf8(),QCryptographicHash::Sha256).toHex();
    return QDir(AppPaths::localDataDir()).filePath("styles/"+QString::fromLatin1(id)+".json");
}

namespace {
std::mutex& marksIoMutex() {
    static std::mutex m;
    return m;
}
} // namespace

bool TextMarks::remove(const QString& key) {
    std::lock_guard<std::mutex> guard(marksIoMutex());
    const auto path=storagePath(key);
    return !QFile::exists(path) || QFile::remove(path);
}

bool TextMarks::write(const QString& key,const QString& revision,const Spans& spans,
                      const std::function<bool()>& shouldWrite) {
    std::lock_guard<std::mutex> guard(marksIoMutex());
    if (shouldWrite && !shouldWrite()) return true;
    const auto path=storagePath(key);
    if (spans.isEmpty()) return !QFile::exists(path) || QFile::remove(path);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QJsonArray records;
    for (const auto& s:spans)
        records.append(QJsonArray{s.start,s.end,s.style.fore,s.style.back,s.style.flags});
    const auto data=QJsonDocument(QJsonObject{{"version",1},{"revision",revision},{"spans",records}})
        .toJson(QJsonDocument::Compact);
    return data.size()<=maxFileBytes && AtomicFileWriter::writeBytes(path,data).error==SaveError::None;
}

bool TextMarks::read(const QString& key,const QString& revision,qint64 length,Spans& spans) {
    std::lock_guard<std::mutex> guard(marksIoMutex());
    QFile file(storagePath(key));
    if (!file.exists()) {
        spans.clear();
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto size=file.size();
    if (size<=0 || size>maxFileBytes) return false;
    const auto data=file.read(size);
    if (file.error()!=QFileDevice::NoError || data.size()!=size || size!=file.size()) return false;
    const auto root=QJsonDocument::fromJson(data).object();
    if (root.value("version").toInt()!=1 || root.value("revision").toString()!=revision ||
        !root.value("spans").isArray()) return false;
    Spans result;
    const auto records=root.value("spans").toArray();
    for (const auto& item:records) {
        const auto a=item.toArray();
        if (a.size()!=5) return false;
        const auto start=a.at(0).toInteger(-1),end=a.at(1).toInteger(-1);
        const int fore=a.at(2).toInt(-2),back=a.at(3).toInt(-2),flags=a.at(4).toInt(-1);
        if (start<0 || end<=start || end>length || (!result.isEmpty() && start<result.last().end)
            || fore< -1 || fore>0xffffff || back< -1 || back>0xffffff || (flags&~30)) return false;
        append(result,start,end,{fore,back,flags});
    }
    spans=std::move(result);
    return true;
}
} // namespace litetext
