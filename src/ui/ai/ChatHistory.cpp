#include "AiChatPane.h"
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace litetext {
AiChatPane::Conversation AiChatPane::conversation() const {
    return {m_chatHistory,m_chatModel,m_temperature};
}

bool AiChatPane::fitsArchive(const QList<Conversation>& chats) {
    constexpr qsizetype maxChats = 32;
    constexpr qsizetype maxChars = 32 * 1024 * 1024;
    qsizetype nonEmpty = 0;
    qsizetype remaining = maxChars;
    for (const auto& chat : chats) {
        if (!chat.messages.isEmpty()) ++nonEmpty;
        if (nonEmpty > maxChats) return false;
        for (const auto& message : chat.messages) {
            remaining -= message.content.size();
            if (remaining < 0) return false;
        }
    }
    return true;
}

AiSettings AiChatPane::chatSettings() const {
    auto settings=m_settings;
    settings.model=activeModel();
    return settings;
}

void AiChatPane::restoreConversation(const Conversation& chat) {
    m_chatHistory=chat.messages;
    m_chatModel=chat.model;
    m_temperature=chat.temperature;
    m_attachSelectionCheck->setChecked(false);
    m_lastSnapshot.reset();
    m_lastSnapshotPreview.clear();
    m_sentInput.clear();
    m_lastError.clear();
    m_streamingReply.clear();
    emit chatModelChanged();
}

void AiChatPane::manageChats() {
    if (isBusy()) {
        QMessageBox::information(this,tr("会话"),tr("请先停止当前生成。"));
        return;
    }
    const auto endpoint = m_activeEndpointKey;
    const auto revision = m_endpointRevision;
    auto chats=m_archive.value(endpoint);
    chats.prepend(conversation());
    QDialog dlg(this);
    dlg.setWindowTitle(tr("当前服务的会话 · 仅本次运行保留"));
    dlg.resize(600,445);
    QVBoxLayout root(&dlg);
    QLineEdit filter;
    filter.setPlaceholderText(tr("搜索问题或回复"));
    root.addWidget(&filter);
    QListWidget list;
    root.addWidget(&list);
    QFormLayout options;
    QLineEdit model;
    model.setObjectName("chatModel");
    model.setPlaceholderText(tr("使用全局模型  %1").arg(m_settings.model));
    QDoubleSpinBox temperature;
    temperature.setObjectName("chatTemperature");
    temperature.setRange(-0.1,2);
    temperature.setDecimals(1);
    temperature.setSpecialValueText(tr("服务默认值"));
    temperature.setSingleStep(0.1);
    options.addRow(tr("会话模型"),&model);
    options.addRow(tr("温度（0 到 2）"),&temperature);
    root.addLayout(&options);
    auto search=[&] {
        for (int i=0;i<chats.size();++i) {
            bool hit=filter.text().isEmpty();
            for (const auto& msg:chats.at(i).messages)
                if (msg.content.contains(filter.text(),Qt::CaseInsensitive)) { hit=true; break; }
            list.item(i)->setHidden(!hit);
        }
        if (list.currentItem() && list.currentItem()->isHidden()) list.setCurrentRow(-1);
    };
    auto refresh=[&] {
        list.clear();
        for (const auto& c:std::as_const(chats))
            list.addItem(c.messages.isEmpty()?tr("空会话"):tr("%1 条   %2").arg(c.messages.size()).arg(c.messages.first().content.left(130).simplified()));
        filter.clear();
        list.setCurrentRow(0);
    };
    connect(&list,&QListWidget::currentRowChanged,&dlg,[&](int i){
        model.setEnabled(i >= 0);
        temperature.setEnabled(i >= 0);
        if (i<0) return;
        const QSignalBlocker modelBlock(model), temperatureBlock(temperature);
        model.setText(chats.at(i).model);
        temperature.setValue(chats.at(i).temperature);
    });
    auto rememberOptions = [&] {
        const int row = list.currentRow();
        if (row < 0 || row >= chats.size()) return;
        chats[row].model = model.text().trimmed();
        chats[row].temperature = temperature.value() < 0 ? -1 : temperature.value();
    };
    connect(&model, &QLineEdit::textChanged, &dlg, rememberOptions);
    connect(&temperature, &QDoubleSpinBox::valueChanged, &dlg, rememberOptions);
    connect(&filter,&QLineEdit::textChanged,&dlg,search);
    refresh();
    QDialogButtonBox box(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    box.button(QDialogButtonBox::Ok)->setText(tr("应用并切换"));
    connect(&list,&QListWidget::currentRowChanged,&dlg,[&](int row) {
        box.button(QDialogButtonBox::Ok)->setEnabled(row >= 0);
    });
    root.addWidget(&box);
    connect(&box,&QDialogButtonBox::accepted,&dlg,&QDialog::accept);
    connect(&box,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
    auto action=[&](QString title,auto fn){
        connect(box.addButton(title,QDialogButtonBox::ActionRole),&QPushButton::clicked,&dlg,fn);
    };
    action(tr("删除"),[&] {
        if (list.currentRow()<0) return;
        chats.removeAt(list.currentRow());
        if (chats.isEmpty()) chats.append(Conversation{});
        refresh();
    });
    action(tr("清空"),[&] {
        if (QMessageBox::question(&dlg,tr("清空会话"),tr("清空这个服务的所有对话？"),QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        chats={Conversation{}};
        refresh();
    });
    action(tr("导出"),[&] {
        if (list.currentRow()<0 || revision!=m_endpointRevision) return;
        const auto path=QFileDialog::getSaveFileName(&dlg,tr("导出对话正文（包括已发送的选区）"),"chat.json","JSON (*.json)");
        if (path.isEmpty() || revision!=m_endpointRevision || list.currentRow()<0) return;
        QJsonArray rows;
        for (const auto& m:chats.at(list.currentRow()).messages)
            rows.append(QJsonObject{{"role",m.role},{"content",m.content}});
        auto data=QJsonDocument(rows).toJson();
        QSaveFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(data)!=data.size() || !f.commit())
            QMessageBox::warning(&dlg,tr("导出失败"),f.errorString());
    });
    action(tr("导入"),[&] {
        const auto path=QFileDialog::getOpenFileName(&dlg,tr("导入对话正文"),{},"JSON (*.json)");
        if (path.isEmpty() || revision != m_endpointRevision) return;
        QFile f(path);
        constexpr qint64 limit = 16*1024*1024;
        if (!f.open(QIODevice::ReadOnly) || f.size()>limit) {
            QMessageBox::warning(&dlg,tr("导入失败"),tr("无法读取文件或超过 16 MiB。"));
            return;
        }
        const auto bytes = f.read(limit+1);
        if (bytes.size()>limit || !f.atEnd() || f.error()!=QFileDevice::NoError) {
            QMessageBox::warning(&dlg,tr("导入失败"),tr("无法完整读取文件或超过 16 MiB。"));
            return;
        }
        const auto rows=QJsonDocument::fromJson(bytes).array();
        if (rows.size() > AiRequestSnapshot::maxChatMessages) {
            QMessageBox::warning(&dlg,tr("导入失败"),tr("每个会话最多导入 128 条消息。"));
            return;
        }
        Conversation c;
        for (auto item:rows) {
            auto o=item.toObject();
            auto role=o.value("role").toString();
            if ((role!="user" && role!="assistant") || !o.value("content").isString() ||
                o.value("content").toString().contains(QChar::Null)) break;
            c.messages.append({role,o.value("content").toString()});
        }
        if (rows.isEmpty() || rows.size()!=c.messages.size()) {
            QMessageBox::warning(&dlg,tr("导入失败"),tr("仅接受包含 user 或 assistant 正文的 JSON 数组，正文不能包含空字符。"));
            return;
        }
        chats.prepend(c);
        if (!fitsArchive(chats)) {
            chats.removeFirst();
            QMessageBox::warning(&dlg, tr("导入失败"), tr("当前服务的会话总量超过 32 个或正文内存超过 64 MiB。请先清理旧会话。"));
            return;
        }
        refresh();
    });
    if (dlg.exec()!=QDialog::Accepted || list.currentRow()<0 || revision!=m_endpointRevision || isBusy()) return;
    rememberOptions();
    auto active=chats.takeAt(list.currentRow());
    chats.removeIf([](const Conversation& c){ return c.messages.isEmpty(); });
    m_archive[endpoint]=chats;
    restoreConversation(active);
    renderChatHistory();
    updateActionButtons();
}
} // namespace litetext
