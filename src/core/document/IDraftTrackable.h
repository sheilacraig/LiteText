#pragma once

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <functional>

namespace litetext {

struct DraftEntry;

class IDraftTrackable {
public:
    virtual ~IDraftTrackable() = default;
    virtual void loadDraftContent(const QByteArray& utf8, const DraftEntry& entry) = 0;
    virtual const QString& draftId() const = 0;
    virtual void setDraftId(const QString& id) = 0;
    virtual uint64_t lastSavedDraftVersion() const = 0;
    virtual void markDraftPersisted(uint64_t version) = 0;
    virtual void flushDraftMarks(std::function<void(bool)> done) = 0;
    virtual bool isDraftSynced() const = 0;
    virtual void clearDraftIdentity() = 0;
};

} // namespace litetext
