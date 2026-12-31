#include "LongLineTests.h"
#include <QInputMethodEvent>

namespace litetext {

void LongLineTests::test_document_cache_line_changes() {
    using Scintilla::Internal::LineLayoutCache;
    using Level = Scintilla::Internal::LineLayout::ValidLevel;
    LineLayoutCache cache;
    cache.SetLevel(Scintilla::LineCache::Document);
    auto get = [&](int line, int count, int clock) { return cache.Retrieve(line, 0, 12, clock, 20, count); };
    auto first = get(0, 2, 0);
    auto second = get(1, 2, 0);
    get(0, 2, 0);
    get(1, 2, 0);
    first->validity = second->validity = Level::lines;
    auto third = get(2, 3, 1);
    QCOMPARE(first->validity, Level::checkTextAndStyle);
    QCOMPARE(second->validity, Level::checkTextAndStyle);

    // 扩容后的新行不能比此前访问的两行更早被清退。
    std::weak_ptr oldest = first;
    first.reset();
    cache.TrimToBudget(nullptr, LineLayoutCache::byteBudget - cache.MemoryBytes() + 1);
    QVERIFY(oldest.expired());
    QCOMPARE(get(2, 3, 1).get(), third.get());
    std::weak_ptr deleted = third;
    third.reset();
    second->validity = Level::lines;
    QCOMPARE(get(1, 2, 2).get(), second.get());
    QCOMPARE(second->validity, Level::checkTextAndStyle);
    QVERIFY(deleted.expired());
    cache.SetLevel(Scintilla::LineCache::Page);
    auto page=get(7,8,3);
    std::weak_ptr removed=page;
    page.reset();
    get(0,2,4);
    QVERIFY(removed.expired());
}

void LongLineTests::test_windowed_brace_styles_and_positions() {
    using namespace Scintilla::Internal;
    constexpr int length = 1'200'000;
    constexpr int first = 100'000;
    constexpr int last = first + LineWindow::capacity;
    LineLayout ll(0, length);
    ll.SetUniformPositions(64);
    ll.uniformIndentEnd=100;
    ll.window.commit({first, last, length, first + 100, first + 100, length}, ll);
    QCOMPARE(ll.uniformIndentEnd,0);
    QVERIFY(ll.GetPosition(0) < ll.GetPosition(first));
    QVERIFY(ll.GetPosition(last) < ll.GetPosition(last + 1));
    QVERIFY(ll.GetPosition(last + 1) < ll.GetPosition(length));

    const ForwardRange range(0, length);
    const Sci::Position outside[] = {2, 900'000};
    ll.SetBracesHighlight(range, outside, STYLE_BRACELIGHT, 0, false);
    QCOMPARE(ll.EndLineStyle(), 0);
    QCOMPARE(ll.LastStyle(), 0);
    ll.RestoreBracesHighlight(range, outside, false);
    QCOMPARE(ll.LastStyle(), 0);
    const Sci::Position mixed[] = {first + 1, 900'000};
    ll.styles.set(first + 1, 7);
    ll.SetBracesHighlight(range, mixed, STYLE_BRACELIGHT, 0, false);
    QCOMPARE(int(ll.styles[first + 1]), STYLE_BRACELIGHT);
    QCOMPARE(ll.EndLineStyle(), 0);
    ll.RestoreBracesHighlight(range, mixed, false);
    QCOMPARE(int(ll.styles[first + 1]), 7);
}

void LongLineTests::test_windowed_layout_navigation() {
    ScintillaEditorView view;
    view.resize(1000, 500);
    view.show();
    AppSettings settings;
    settings.fontFamily = QStringLiteral("Arial");
    view.applyEditorPreferences(settings);
    const auto unit = QStringLiteral("文😀\tWi中𠀀é-").toUtf8();
    const QByteArray prefix = "start\r\n";
    const QByteArray row = QByteArray(2'000'000, 'W') + unit.repeated(160000) + QByteArray(2'000'000, 'i');
    const QByteArray original = prefix + row + "\r\nend";
    view.setInitialContent(original, true);
    QTest::qWait(10);
    const int first = int(prefix.size());
    const int last = first + int(row.size());
    const auto x = [&](int pos) { return int(view.send(SCI_POINTXFROMPOSITION, 0, pos)); };
    const auto y = int(view.send(SCI_POINTYFROMPOSITION, 0, first) + view.send(SCI_TEXTHEIGHT, 1) / 2);
    const int middle = first + 2'000'000 + 80000 * int(unit.size());
    for (const int pos : {first, first + 1'500'000, middle, last - 40000, last - 1, middle + 3, first + 8}) {
        view.setByteSelection(pos, pos);
        view.viewport()->repaint();
        const int px = x(pos);
        QVERIFY2(px >= 0 && px < view.viewport()->width(), qPrintable(QString("pos=%1 x=%2").arg(pos).arg(px)));
        QCOMPARE(view.send(SCI_POSITIONFROMPOINTCLOSE, px, y), pos);
        QCOMPARE(view.send(SCI_GETCURRENTPOS), pos);
        view.insertUtf8AtCaret("x");
        QCOMPARE(view.send(SCI_GETCHARAT, pos), 'x');
        view.document()->undo();
        QCOMPARE(view.document()->byteLength(), original.size());
    }
    // 横向拖动跨过多个排版窗口，验证屏幕命中和字节坐标可往返。
    const auto span = view.send(SCI_GETSCROLLWIDTH);
    QVERIFY(span > 1000000);
    const QList<qint64> offsets{span / 8, span * 44 / 100, span * 70 / 100, span * 94 / 100,
                                span - 180000, span - 80000, span - 1000, span / 2, span / 16, 0};
    for (const auto offset : offsets) {
        view.send(SCI_SETXOFFSET, offset);
        view.viewport()->repaint();
        // 坐标可以在未测量区间内插值，还要确认实际绘制的视口中有字形。
        const int height = int(view.send(SCI_TEXTHEIGHT, 1));
        const auto pixels = view.viewport()->grab(QRect(340, y - height / 2 + 2, 320, height - 4)).toImage();
        QVERIFY(!pixels.isNull());
        bool hasInk = false;
        for (int rowIndex = 0; rowIndex < pixels.height() && !hasInk; ++rowIndex)
            for (int col = 1; col < pixels.width(); ++col)
                if (pixels.pixel(col, rowIndex) != pixels.pixel(0, rowIndex)) {
                    hasInk = true;
                    break;
                }
        QVERIFY2(hasInk, qPrintable(QString("empty viewport at %1 of %2").arg(offset).arg(span)));
        const int pos = int(view.send(SCI_POSITIONFROMPOINTCLOSE, 503, y));
        QVERIFY(pos > first && pos < last);
        QVERIFY((view.send(SCI_GETCHARAT, pos) & 0xc0) != 0x80);
        const auto pixel = x(pos);
        QVERIFY2(qAbs(pixel - 503) < 50,
                 qPrintable(QString("offset=%1 pos=%2 x=%3").arg(offset).arg(pos).arg(pixel)));
    }
    view.setByteSelection(middle, middle);
    view.setSearchHighlights(QStringLiteral("文😀"), {});
    view.viewport()->repaint();
    QTRY_VERIFY_WITH_TIMEOUT(view.send(SCI_INDICATORVALUEAT, ScintillaEditorView::kSearchMatchIndicator, middle), 3000);
    QVERIFY(view.lastHighlightScanBytes() < 65536);
    QCOMPARE(view.document()->allBytes(), original);
    QVERIFY(!view.document()->isModified());
}

void LongLineTests::test_long_line_ime_context() {
    ScintillaEditorView view;
    const auto unit = QStringLiteral("甲😀乙𠀀").toUtf8();
    const auto original = unit.repeated(200000);
    view.setInitialContent(original, true);
    const auto mid = original.size() / 2;
    view.setByteSelection(mid, mid + 7);
    const auto surrounding = view.inputMethodQuery(Qt::ImSurroundingText).toString();
    const int cursor = view.inputMethodQuery(Qt::ImCursorPosition).toInt();
    const int anchor = view.inputMethodQuery(Qt::ImAnchorPosition).toInt();
    QVERIFY(!surrounding.contains(QChar::ReplacementCharacter));
    QVERIFY(surrounding.toUtf8().size() <= 8192);
    QCOMPARE(surrounding.mid(anchor, cursor - anchor), QStringLiteral("甲😀"));
    QCOMPARE(view.inputMethodQuery(Qt::ImCurrentSelection).toString(), QStringLiteral("甲😀"));
    view.setByteSelection(0, original.size());
    QVERIFY(!view.inputMethodQuery(Qt::ImCurrentSelection).isValid());
    QCOMPARE(view.inputMethodQuery(Qt::ImAnchorPosition).toInt(), 0);
    QCOMPARE(view.inputMethodQuery(Qt::ImCursorPosition).toInt(), view.inputMethodQuery(Qt::ImSurroundingText).toString().size());

    view.setByteSelection(mid, mid);
    QInputMethodEvent event;
    event.setCommitString(QStringLiteral("中文"));
    QApplication::sendEvent(&view, &event);
    QCOMPARE(view.document()->readRange(mid, 6), QStringLiteral("中文").toUtf8());
    view.document()->undo();
    QCOMPARE(view.document()->allBytes(), original);
}

void LongLineTests::test_windowed_layout_cache_and_resize() {
    using Scintilla::Internal::LineLayoutCache;
    LineLayoutCache cache;
    cache.SetLevel(Scintilla::LineCache::Page);
    auto layout = cache.Retrieve(0, 0, 100'000'000, 0, 20, 1);
    layout->ClearPositions();
    QVERIFY(layout->MemoryBytes() < 512 * 1024);

    ScintillaEditorView view;
    view.resize(950, 510);
    view.show();
    const QByteArray text(1'100'000, 'x');
    view.setInitialContent(text, true);
    view.send(SCI_SETCARETSTYLE,CARETSTYLE_BLOCK);
    const auto width=[&]{return view.send(SCI_POINTXFROMPOSITION,0,text.size())-view.send(SCI_POINTXFROMPOSITION,0,0);};
    const auto normal=width();
    view.send(SCI_SETZOOM,6);
    view.viewport()->repaint();
    QVERIFY(width()>normal);
    view.send(SCI_SETZOOM,0);
    view.setByteSelection(text.size(), text.size());
    view.viewport()->repaint();
    auto* doc = view.document();
    QVERIFY(doc->replaceRange(1, text.size(), "hello", doc->contentVersion()));
    view.viewport()->repaint();
    QCOMPARE(doc->allBytes(), QByteArray("xhello"));
    QVERIFY(!doc->usesLongLineMode());
    doc->undo();
    view.viewport()->repaint();
    QCOMPARE(doc->allBytes(), text);
    QVERIFY(doc->usesLongLineMode());
}

} // namespace litetext
